#!/usr/bin/env python3
"""Build the RAM-only A32 loader and matched LZ4 image, without device access."""
import argparse
import gzip
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SPL = HERE.parent / "spl"
sys.path.insert(0, str(HERE.parent / "lib"))
sys.path.insert(0, str(ROOT / "build/tools"))
import device_profile as profiles  # noqa: E402
import fdt_edit as fdt_mod  # noqa: E402
import kernel_gzip as kg  # noqa: E402
import lz4_frame  # noqa: E402
from toolchain import find_clang, find_lld, linker_env as make_linker_env, load_module  # noqa: E402
PIN = "f943a88389c8fd70a6b0d061a88267465e143c7ca6ea2b75837ab20f5b60c739"


def sha(data): return hashlib.sha256(data).hexdigest()


def fnv(data):
    result = 2166136261
    for byte in data: result = (result ^ byte) * 16777619 & 0xffffffff
    return result


def toc_items(package):
    result = {}
    for index in range(struct.unpack_from("<I", package, 32)[0]):
        at = 64 + index * 368
        name = package[at:at + 64].split(b"\0", 1)[0].decode()
        offset, size = struct.unpack_from("<2I", package, at + 64)
        assert offset + size <= len(package) and name not in result
        result[name] = package[offset:offset + size]
    assert result.keys() == {"u-boot", "monitor", "dtbo", "dtb"}
    return result


def vendor_version_message(code):
    """Use the pinned build's literals used by the vendor command-line builder."""
    matches = list(re.finditer(rb"(\d{2}/\d{2}/\d{4})\0(2018\.05)\0 uboot_message=%s\(%s-%s\)\0(\d{2}:\d{2}:\d{2})\0", code))
    assert len(matches) == 1, "vendor version-message literals changed"
    date, version, time = (value.decode("ascii") for value in matches[0].groups())
    return f"uboot_message={version}({date}-{time})"


def model_policy(target, inventory):
    compatibility = json.loads((HERE.parent / "contracts/compatibility.json").read_text())["targets"]
    contract = compatibility[target]
    package = (ROOT / "work" / target / "boot-gzip/boot-package.bin").read_bytes()
    assert sha(package) == contract["package_sha256"]
    env = dict(item.split(b"=", 1) for item in (inventory / "env.bin").read_bytes()[4:].split(b"\0") if b"=" in item)
    prefix = (inventory / "prefix.bin").read_bytes()
    assert prefix[512:520] == b"EFI PART"
    table, count, entry_size = struct.unpack_from("<QII", prefix, 512 + 72)
    assert count <= 128 and entry_size == 128 and (table * 512 + count * entry_size) <= len(prefix)
    partitions, boot_lba, logo_partition = [], None, None
    for index in range(count):
        entry = prefix[table * 512 + index * entry_size:table * 512 + (index + 1) * entry_size]
        if not any(entry[:16]): continue
        name = entry[56:128].decode("utf-16-le").rstrip("\0")
        assert re.fullmatch(r"[A-Za-z0-9_-]+", name)
        partitions.append(f"{name}@mmcblk0p{index + 1}")
        if name == "boot": boot_lba = struct.unpack_from("<Q", entry, 32)[0]
        if name == "boot-resource":
            first, last = struct.unpack_from("<QQ", entry, 32)
            assert 0 < first <= last < 0x100000000
            logo_partition = (first, last - first + 1)
    assert boot_lba is not None and logo_partition is not None
    profile = next(item for item in profiles.load_profiles() if item["id"] == target)
    logo = {"partition_lba": logo_partition[0], "partition_sectors": logo_partition[1],
            "width": profile["bootlogo_width"], "height": profile["bootlogo_height"],
            "source": "mutable p2 BOOTLOGO.BMP; FAT16/FAT32; physical 24-bit BMP",
            "kernel_handoff": "stock allocation, warm display and disp_reserve; kernel copies and frees the source"}
    handoff = json.loads((HERE / "vendor-handoff.json").read_text())
    allocation = handoff["models"][target]
    assert handoff["version"] == 1 and handoff["ram_bytes"] == [0x40000000, 0x80000000]
    assert allocation["package_sha256"] == sha(package)
    assert allocation["environment_sha256"] == sha((inventory / "env.bin").read_bytes())
    source_prefix = (ROOT / "work" / target / "boot-prefix.img").read_bytes()
    assert allocation["prefix_sha256"] == sha(source_prefix)
    assert prefix == source_prefix[:len(prefix)], "inventory GPT differs from the proven release input"
    logo["framebuffer_from_ram_end"] = allocation["framebuffer_from_ram_end"]
    logo["proven_ram_bytes"] = handoff["ram_bytes"]
    for ram in handoff["ram_bytes"]:
        address = 0x40000000 + ram - logo["framebuffer_from_ram_end"]
        assert allocation["allocations"][str(ram)] == address
        assert 0x50000000 <= address < address + logo["width"] * logo["height"] * 4 <= 0x40000000 + ram
        # Bound whole arenas, including stacks/tables, rather than today's payload
        # lengths. Future growth inside an arena cannot invalidate this proof.
        arenas = {"kernel": (0x40080000, 0x42000000), "initrd": (0x42000000, 0x42100000),
                  "SPL firmware staging": (0x42e00000, 0x42f00000), "FDT": (0x44000000, 0x44100000),
                  "image": (0x45000000, 0x46000000), "BL31 reservation": (0x48000000, 0x49000000),
                  "loader, stack and A32 tables": (0x4a000000, 0x4a100000),
                  "DTBO and TOC DTB": (0x4a100000, 0x4a300000), "records": (0x4a300000, 0x4a304000),
                  "default logo": (0x4a304000, 0x4a314000),
                  "SPL A64 tables": (0x4a400000, 0x4a403000), "BMP": (0x4b400000, 0x4b800000)}
        for name, (start, end) in arenas.items():
            assert address + 0x400000 <= start or end <= address, (name, ram, address)
    logo["nonoverlap_arenas"] = arenas
    assert 0 < logo["width"] * logo["height"] * 4 <= 0x400000
    values = {key.decode(): value.decode() for key, value in env.items()}
    values.update(partitions=":".join(partitions), snum="@SERIAL@")
    command = values["setargs_mmc"]
    assert re.match(r"setenv\s+bootargs ", command)
    command = re.sub(r"^setenv\s+bootargs ", "", command)
    def expand(match):
        key = match[1]
        assert key in values, f"unresolved bootargs field: {key}"
        return values[key]
    command = re.sub(r"\$\{([^}]+)\}", expand, command)
    assert "${" not in command and "disp_reserve=" not in command
    # The early console would print about 20 ms of messages; the kernel log keeps them all.
    command = command.replace("earlyprintk=sunxi-uart,0x05000000 ", "")
    command += (" androidboot.mode=normal androidboot.serialno=@SERIAL@"
                " androidboot.hardware=sun50iw9p1 boot_type=1 androidboot.boot_type=1"
                " androidboot.secure_os_exist=0 gpt=1 " + vendor_version_message(toc_items(package)["u-boot"]) +
                " disp_reserve=@RESERVE@ bootreason=@BOOTREASON@ lcd_type=@PANEL@ @ANDROID@")
    strap = contract["vendor_pe6_lcd_type"]
    rule = {("old", "old"): 0, ("boe", "boe"): 1, ("old", "boe"): 2}[strap["high"], strap["low"]]
    panel_contract = json.loads((HERE / "panel-contract.json").read_text())
    assert panel_contract["version"] == 1 and panel_contract["counter_hz"] == 24000000
    panel = panel_contract["models"][target]
    assert panel["package_sha256"] == sha(package)
    assert panel["vendor_uboot_sha256"] == sha(toc_items(package)["u-boot"])
    assert (panel["rule"], panel["high"], panel["low"]) == (rule, strap["high"], strap["low"])
    assert type(panel["pull_up"]) is bool
    policy = {"target": target, "model_id": sorted(compatibility).index(target) + 1,
            "panel_rule": rule, "panel_pull_up": panel["pull_up"],
            "panel_contract": panel, "bootargs_template": command, "boot_partition_lba": boot_lba,
            "boot_logo": logo,
            "package_sha256": sha(package), "environment_sha256": sha((inventory / "env.bin").read_bytes()),
            "native_record_version": 2, "native_record_bytes": 240,
            "bootreason_policy": "vendor PMIC reg20/reg00 classifier and unknown-only regf0 fallback",
            "bootreason_values": ["button", "irq", "usb", "charger", "battery", "unknow"],
            "bootreason_sources": ["unknown", "poweron", "pmu-f0-fallback"]}
    policy["native_panel"] = {"record_address": 0x4a300280, "record_bytes": 128, "record_version": 2,
        "streams_address": 0x4a302000, "streams_capacity": 0x2000,
        "producer": "SPL: PI15 power, PI14 reset 30/15/50/100 ms minimum waits, PE6 strap and non-blocking SPI9 stream, polled between card reads",
        "consumer": "A32 loader: used only when every wait is proved, live pins match and stream state validates; otherwise it redoes what remains"}
    policy["kernel_decoder"] = {"source": "native/lz4-stream.c", "flags": "-O2 -munaligned-access",
        "sliced": True, "overlaps_display_waits": True}
    policy["early_display"] = {"runs_in": "a32-loader", "record_address": 0x4a300300, "record_bytes": 80,
        "vendor_dtb_sha256": sha(toc_items(package)["dtb"]),
        "first_frame": "A32 loader after BL31, before kernel unpack; panel/SPI/DE/TCON initialized",
        "kernel_handoff": "vendor warm display metadata only after validated ready record"}
    display = load_module("native_display_builder", HERE / "build-display.py")
    display.contracts(target, policy)
    policy["early_display"]["handoff"] = display.handoff(target, policy)
    return policy


# While Linux starts, it sleeps a 10 ms timer tick for each new kernel thread and 100 ms for the
# root partition, although both are ready much sooner. Offsets in each unpacked kernel, by the
# first digits of its SHA-256: the schedule_hrtimeout call in wait_task_inactive, the msleep call
# in prepare_namespace, yield, system_state, _etext, schedule_hrtimeout.
START_WAITS = {
    "bebac83c": (0x487f8, 0xc9155c, 0x8ef6ac, 0xf3de84, 0x900000, 0x8f328c),  # rg28xx
    "39cf8c3e": (0x487f8, 0xc9155c, 0x8f1f74, 0xf3de84, 0x900000, 0x8f5b54),  # rg34xx
    "1332da28": (0x487f8, 0xcc155c, 0x906e1c, 0xf6de84, 0x920000, 0x90a9fc),  # rg34xxsp
    "71d73e1d": (0x487c4, 0xcb155c, 0x8f4464, 0xf5de84, 0x910000, 0x8f8044),  # rg35xxh
    "d10411bd": (0x487f8, 0xd0155c, 0x93b16c, 0xfbde84, 0x950000, 0x93ed4c),  # rg35xxplus
    "dceb8673": (0x487c4, 0xcb155c, 0x8f4344, 0xf5de84, 0x910000, 0x8f7f24),  # rg35xxpro
    "302f3f49": (0x487f8, 0xca155c, 0x8f248c, 0xf4de84, 0x900000, 0x8f606c),  # rg35xxsp
    "74693b08": (0x487c4, 0xcc155c, 0x909104, 0xf6de84, 0x920000, 0x90cce4),  # rg40xxh
    "8eebdca7": (0x487c4, 0xcc155c, 0x90a0cc, 0xf6de84, 0x920000, 0x90dcac),  # rg40xxv
    "097aa5fd": (0x487c4, 0xcb155c, 0x8f54cc, 0xf5de84, 0x910000, 0x8f90ac),  # rgcubexx
    "3328c2fa": (0x487f8, 0xcc155c, 0x90607c, 0xf6de84, 0x920000, 0x909c5c),  # rgsp
}


def shorten_start_waits(kernel):
    """Let both waits yield to other tasks instead. After startup, wait_task_inactive sleeps as before."""
    thread_wait, root_wait, yield_, state, etext, sleep = START_WAITS[sha(kernel)[:8]]
    stub = etext - 0x100  # in the zero padding that ends the kernel's code
    page = (state >> 12) - (stub >> 12)
    def branch(at, to, link=1): return 0x14000000 | link << 31 | (to - at) >> 2 & 0x3ffffff
    kernel = bytearray(kernel)
    assert not any(kernel[stub:etext])
    assert struct.unpack_from("<I", kernel, thread_wait)[0] == branch(thread_wait, sleep)
    assert struct.unpack_from("<I", kernel, root_wait - 4)[0] == 0x52800c80  # mov w0, #100
    struct.pack_into("<5I", kernel, stub,
                     0x90000010 | (page & 3) << 29 | page >> 2 << 5,  # adrp x16, system_state
                     0xb9400210 | (state & 0xfff) >> 2 << 10,         # ldr w16, [x16, :lo12:system_state]
                     0x35000050,                                      # cbnz w16, 1f (startup is over)
                     branch(stub + 12, yield_, link=0),
                     branch(stub + 16, sleep, link=0))                # 1:
    struct.pack_into("<I", kernel, thread_wait, branch(thread_wait, stub))
    struct.pack_into("<I", kernel, root_wait, branch(root_wait, yield_))
    return bytes(kernel)


def build(target, inventory, output, single_cpu=False, kernel_probes=False, persistent=False, raw_capsule=False):
    assert not (persistent and raw_capsule), "choose one attempt mode"
    assert not output.exists(), "use a fresh immutable output directory"
    assert not single_cpu or kernel_probes, "single-CPU diagnosis requires kernel probes"
    assert not (persistent or raw_capsule) or not kernel_probes, "persistent builds require unmodified kernel/monitor"
    policy = model_policy(target, inventory)
    if persistent:
        policy["persistent_boot"] = {"version": 1, "pending_magic": 0x42535031,
            "lab_request": 0x42534c31, "lab_running": 0x42534c32,
            "journal_operation": 3, "cookie": "fnv1a32(raw generation32); zero forbidden",
            "healthy_media_writes": False, "failure_recovery": "restore-stock64K-and-system-reset"}
    if raw_capsule:
        policy["persistent_boot"] = {"version": 2, "pending_magic": 0x42535031,
            "cookie": "fnv1a32(raw generation32); zero forbidden", "commit_owner": "raw-capsule-outer",
            "inner_mode": "adopt-only", "healthy_media_writes": False,
            "failure_recovery": "watchdog reset then outer raw stock; no inner media restore"}
        policy["raw_capsule"] = json.loads((HERE / "capsule/contract.json").read_text())
    assert "maxcpus=" not in policy["bootargs_template"]
    policy["diagnostic_maxcpus"] = 1 if single_cpu else None
    policy["kernel_probes"] = kernel_probes
    if single_cpu: policy["bootargs_template"] += " maxcpus=1"
    archive = ROOT / "work/h700-loader/mainline/u-boot-v2026.10.tar.gz"
    assert sha(archive.read_bytes()) == PIN
    source_image = ROOT / "work" / target / "boot-gzip/boot.img"
    original = source_image.read_bytes()
    source_manifest = json.loads(source_image.with_name("manifest.json").read_text())
    assert sha(original) == source_manifest["boot_image_sha256"]
    parts, end = kg.split(original)
    assert end == len(original) and not parts[2] and not parts[3]
    kernel = gzip.decompress(parts[0])
    assert sha(kernel) == source_manifest["kernel_sha256"]
    # Binary probes are restricted to the one inspected vendor Image.
    assert not kernel_probes or sha(kernel) == "1332da28ef5dd078963c98cc4e11de816b8fddc7c7b75dab93b79eda68d01bf0"
    kernel = shorten_start_waits(kernel)
    source_kernel_sha256 = sha(kernel)
    output.mkdir(parents=True)
    clang = find_clang()
    lld = find_lld()
    linker_env = make_linker_env(lld)
    if kernel_probes:
        subprocess.run([clang, "--target=aarch64-none-elf", "-c", str(HERE / "kernel-fault64.S"),
                        "-o", str(output / "kernel-fault.o")], check=True)
        (output / "kernel-fault.ld").write_text("SECTIONS { .text 0x4098d640 : { *(.text*) } }\n")
        subprocess.run([str(lld), "-T", str(output / "kernel-fault.ld"), "--oformat=binary",
                        str(output / "kernel-fault.o"), "-o", str(output / "kernel-fault.bin")],
                       check=True, env=linker_env)
        fault_code = (output / "kernel-fault.bin").read_bytes()
        fault_offset = 0x4098d640 - 0x40080000
        assert len(fault_code) == 0x9c0 and kernel[fault_offset:fault_offset + len(fault_code)] == bytes(len(fault_code))
        kernel = kernel[:fault_offset] + fault_code + kernel[fault_offset + len(fault_code):]
        subprocess.run([clang, "--target=aarch64-none-elf", "-c", str(HERE / "initcall64.S"),
                        "-o", str(output / "initcall.o")], check=True)
        (output / "initcall.ld").write_text(
            "initcall_resume = 0x40083958; SECTIONS { .text 0x4098d680 : { *(.text*) } }\n")
        subprocess.run([str(lld), "-T", str(output / "initcall.ld"), "--oformat=binary",
                        str(output / "initcall.o"), "-o", str(output / "initcall.bin")],
                       check=True, env=linker_env)
        initcall = (output / "initcall.bin").read_bytes()
        stub_offset, hook_offset = 0x4098d680 - 0x40080000, 0x3954
        assert len(initcall) == 164 and kernel[stub_offset:stub_offset + len(initcall)] == bytes(len(initcall))
        assert struct.unpack_from("<I", kernel, hook_offset)[0] == 0xa9b77bfd
        kernel = bytearray(kernel)
        kernel[stub_offset:stub_offset + len(initcall)] = initcall
        struct.pack_into("<I", kernel, hook_offset, 0x14000000 | ((0x4098d680 - 0x40083954) >> 2))
        kernel = bytes(kernel)
    parts[0] = lz4_frame.compress(kernel)
    package = (ROOT / "work" / target / "boot-gzip/boot-package.bin").read_bytes()
    assert sha(package) == policy["package_sha256"]
    toc = toc_items(package)
    source_monitor_sha256 = sha(toc["monitor"])
    if kernel_probes:
        subprocess.run([clang, "--target=aarch64-none-elf", "-c", str(HERE / "monitor-probe64.S"),
                        "-o", str(output / "monitor-probe.o")], check=True)
        (output / "monitor-probe.ld").write_text(
            "psci_resume = 0x480098e0; SECTIONS { .text 0x480000c0 : { *(.text*) } }\n")
        subprocess.run([str(lld), "-T", str(output / "monitor-probe.ld"), "--oformat=binary",
                        str(output / "monitor-probe.o"), "-o", str(output / "monitor-probe.bin")],
                       check=True, env=linker_env)
        monitor_probe = (output / "monitor-probe.bin").read_bytes()
        monitor = bytearray(toc["monitor"])
        assert len(monitor_probe) == 40 and monitor[0xc0:0xf8] == bytes(56)
        assert struct.unpack_from("<I", monitor, 0x98dc)[0] == 0xa9be7bfd
        assert struct.unpack_from("<I", monitor, 0x159d0)[0] == 0xa94847f0
        monitor[0xc0:0xf8] = monitor_probe.ljust(56, b"\0")
        for at, destination in ((0x98dc, 0xc0),):
            struct.pack_into("<I", monitor, at, 0x14000000 | (((destination - at) >> 2) & 0x3ffffff))
        toc["monitor"] = bytes(monitor)
    monitor = toc["monitor"]
    (output / "monitor.bin").write_bytes(monitor)
    # Firmware keeps untouched stock toc["dtb"] at 0x4a200000; only image.bin's
    # Linux FDT differs: it defers sdc1 and skips waiting for rails that are always on.
    linux_dtb = bytearray(toc["dtb"])
    fdt_mod.replace(linux_dtb, "sdmmc@04021000", "status", b"okay\0", b"late\0")
    for rail in ("dcdc1", "dcdc2", "dcdc3", "aldo3", "aldo4", "bldo2", "cldo3", "vmid"):
        fdt_mod.replace(linux_dtb, f"regulators@0/{rail}", "regulator-enable-ramp-delay",
                        struct.pack(">I", 1000), struct.pack(">I", 0))
    parts[4] = bytes(linux_dtb)
    # RCU waits stay quick after startup, unlike in the stock boot image: closing a button
    # device otherwise takes 26-60 ms, and each frontend program closes several.
    cmdline = (b"loglevel=1 rcupdate.rcu_expedited=1 rootfstype=ext4 elevator=noop"
               b" initcall_blacklist=deeplay_encrypt_init,vin_init,brd_init")
    image = kg.join(original[:2048], parts, cmdline)
    assert len(image) <= 0x1000000 and len(image) % 512 == 0
    (output / "image.bin").write_bytes(image)
    (output / "kernel.bin").write_bytes(kernel)
    (output / "policy.json").write_text(json.dumps(policy, indent=2) + "\n")
    lib = output / "libfdt"
    lib.mkdir()
    with tarfile.open(archive) as tar:
        for member in tar.getmembers():
            if member.isfile() and member.name.startswith("u-boot-2026.10/scripts/dtc/libfdt/"):
                (lib / Path(member.name).name).write_bytes(tar.extractfile(member).read())
    shim = output / "freestanding"
    shim.mkdir()
    (shim / "stdlib.h").write_text("#include <stddef.h>\n")
    (shim / "string.h").write_text("""#ifndef BASEOS_STRING_H
#define BASEOS_STRING_H
#include <stddef.h>
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
void *memchr(const void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
size_t strnlen(const char *, size_t);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
char *strchr(const char *, int);
char *strrchr(const char *, int);
#endif
""")
    binding = load_module("baseos_fdt_contract", HERE.parent / "contracts/fdt-contract.py")
    inputs = [HERE / name for name in ("entry32.S", "loader.c", "runtime.c")]
    inputs += [HERE / "lz4-stream.c", SPL / "native-handoff.h", Path(__file__), HERE / "lz4-stream.h",
               SPL / "native-panel.h",
               HERE / "panel-probe.h", HERE / "panel-contract.json",
               HERE / "boot-logo-file.h", HERE / "boot-logo-pixels.h", SPL / "native-logo.h",
               HERE / "build-display.py", HERE / "early-display.c", HERE / "display-engine.json",
               HERE / "display-handoff.json",
               HERE / "panel-init.json", HERE / "panel-spi9.h", SPL / "native-display.h",
               HERE / "vendor-handoff.json", HERE / "derive-handoff.py",
               ROOT / "devices.json", ROOT / "build/tools/device_profile.py", ROOT / "build/tools/fdt_edit.py",
               HERE.parent / "lib/lz4_frame.py", HERE.parent / "lib/toolchain.py",
               HERE / "kernel-trace64.S", HERE / "check-entry64.c",
               HERE / "kernel-fault64.S",
               HERE / "monitor-probe64.S", HERE / "initcall64.S",
               *[SPL / name for name in ("native-boot.c", "native-cache.c", "native-cache-off.S", "dram-select.c")]]
    if persistent or raw_capsule:
        inputs += [SPL / name for name in ("early-mmc.c", "build-early-mmc.py",
                                          "persistent-attempt.h", "stock-resume64.S", "dram-retry64.S")]
        inputs.append(ROOT / "rootfs/src/native-attempt.h")
        inputs.append(HERE.parent / "contracts/fdt-contract.py")
    if raw_capsule:
        # Derived payload FNV/cookie headers and final binaries are excluded to avoid a generation cycle.
        inputs += [HERE / "capsule" / name for name in
                   ("contract.json", "build.py", "entry.S", "capsule.c", "payloads.S", "include/string.h")]
    source_boot0 = (inventory / "boot0.bin").read_bytes()
    default_bmp_path = ROOT / "work" / target / "bootlogo.bmp"
    if not default_bmp_path.is_file():
        subprocess.run([str(ROOT / "build/tools/make-bootlogo.sh"), target], check=True)
    default_bmp = default_bmp_path.read_bytes()
    logo_w, logo_h = policy["boot_logo"]["width"], policy["boot_logo"]["height"]
    assert len(default_bmp) >= 54 and default_bmp[:2] == b"BM"
    bmp_off = struct.unpack_from("<I", default_bmp, 10)[0]
    bmp_w, bmp_h_raw = struct.unpack_from("<Ii", default_bmp, 18)
    bmp_h = abs(bmp_h_raw)
    assert (bmp_w, bmp_h) == (logo_w, logo_h), f"bootlogo.bmp dimensions {bmp_w}x{bmp_h} != {logo_w}x{logo_h}"
    assert default_bmp[26] == 1 and default_bmp[28] == 24 and struct.unpack_from("<I", default_bmp, 30)[0] == 0
    bmp_stride = (bmp_w * 3 + 3) & ~3
    default_argb = bytearray(logo_w * logo_h * 4)
    top_down = bmp_h_raw < 0
    for y in range(logo_h):
        row_at = bmp_off + (y if top_down else logo_h - 1 - y) * bmp_stride
        row = default_bmp[row_at:row_at + logo_w * 3]
        for x in range(logo_w):
            b, g, r = row[x * 3], row[x * 3 + 1], row[x * 3 + 2]
            struct.pack_into("<I", default_argb, (y * logo_w + x) * 4, 0xff000000 | (r << 16) | (g << 8) | b)
    default_logo_lz4 = lz4_frame.compress(bytes(default_argb))
    assert len(default_logo_lz4) <= 0x10000, f"default logo LZ4 exceeds 64 KiB: {len(default_logo_lz4)}"
    full_sectors = len(default_bmp) // 512
    assert full_sectors >= 4
    # Sample sector 0 (BMP header + bottom edge) plus three spread peak-entropy
    # sectors inside the rendered artwork so editing the center logo never
    # collides with flat background sectors.
    rich_secs = [s for s in range(1, full_sectors)
                 if len(set(default_bmp[s * 512:(s + 1) * 512])) > 10]
    if len(rich_secs) >= 3:
        n = len(rich_secs)
        bands = (rich_secs[:n // 3], rich_secs[n // 3:(2 * n) // 3], rich_secs[(2 * n) // 3:])
        picks = [max(band, key=lambda s: len(set(default_bmp[s * 512:(s + 1) * 512]))) for band in bands]
        sample_secs = (0, picks[0], picks[1], picks[2])
    else:
        sample_secs = (0, full_sectors // 3, full_sectors // 2, (full_sectors * 2) // 3)
    assert list(sample_secs) == sorted(set(sample_secs)) and sample_secs[-1] < full_sectors
    sample_crcs = tuple(zlib.crc32(default_bmp[s * 512:(s + 1) * 512]) & 0xffffffff for s in sample_secs)
    default_logo_fnv = fnv(default_bmp)
    default_logo_pixel_fnv = fnv(bytes(default_argb))
    generation = hashlib.sha256(json.dumps(policy, sort_keys=True).encode() + bytes.fromhex(sha(image)) +
                                bytes.fromhex(PIN) + source_boot0 + default_bmp +
                                b"".join(path.read_bytes() for path in inputs)).digest()
    if persistent or raw_capsule:
        assert fnv(generation), "zero-cookie generation cannot be installed"
    header = (f"#define BASEOS_MODEL_ID {policy['model_id']}u\n"
              f"#define BASEOS_PANEL_RULE {policy['panel_rule']}\n"
              f"#define BASEOS_PANEL_PULL_UP {int(policy['panel_pull_up'])}\n"
              f"#define BASEOS_LOGO_PARTITION_SECTOR {policy['boot_logo']['partition_lba']}u\n"
              f"#define BASEOS_LOGO_PARTITION_SECTORS {policy['boot_logo']['partition_sectors']}u\n"
              f"#define BASEOS_LOGO_WIDTH {policy['boot_logo']['width']}u\n"
              f"#define BASEOS_LOGO_HEIGHT {policy['boot_logo']['height']}u\n"
              f"#define BASEOS_LOGO_RAM_END_OFFSET {policy['boot_logo']['framebuffer_from_ram_end']}u\n"
              f"#define BASEOS_DEFAULT_LOGO_BYTES {len(default_bmp)}u\n"
              f"#define BASEOS_DEFAULT_LOGO_FNV 0x{default_logo_fnv:08x}u\n"
              f"#define BASEOS_DEFAULT_LOGO_PIXEL_FNV 0x{default_logo_pixel_fnv:08x}u\n"
              f"#define BASEOS_DEFAULT_LOGO_LZ4_BYTES {len(default_logo_lz4)}u\n"
              f"#define BASEOS_DEFAULT_LOGO_SAMPLE_SECS {{{','.join(f'{s}u' for s in sample_secs)}}}\n"
              f"#define BASEOS_DEFAULT_LOGO_SAMPLE_CRCS {{{','.join(f'0x{c:08x}u' for c in sample_crcs)}}}\n"
              f"#define BASEOS_DISPLAY_BOOT_DISP 0x{policy['early_display']['handoff']['boot_disp']:x}u\n"
              f"#define BASEOS_DISPLAY_BOOT_DISP1 0x{policy['early_display']['handoff']['boot_disp1']:x}u\n"
              f"#define BASEOS_DISPLAY_BOOT_DISP2 0x{policy['early_display']['handoff']['boot_disp2']:x}u\n"
              f"#define BASEOS_IMAGE_BYTES {len(image)}u\n#define BASEOS_IMAGE_FNV 0x{fnv(image):08x}u\n"
              f"#define BASEOS_IMAGE_CRC32 0x{zlib.crc32(image) & 0xffffffff:08x}u\n"
              f"static const unsigned char baseos_generation[32] = {{{','.join(map(str,generation))}}};\n"
              f"static const char baseos_bootargs_template[] = {json.dumps(policy['bootargs_template'])};\n"
              "static const char *const baseos_display_reserve[2] = {" +
              ",".join(json.dumps(f"{policy['boot_logo']['width'] * policy['boot_logo']['height'] * 4},0x{0x40000000 + ram - policy['boot_logo']['framebuffer_from_ram_end']:x}")
                        for ram in policy["boot_logo"]["proven_ram_bytes"]) + "};\n" +
              "static const char *const baseos_dram_properties[24] = {" +
              ",".join(json.dumps(name) for name in binding.DRAM_PROPERTIES) + "};\n")
    (output / "native-generated.h").write_text(header)
    (output / "logo-default.lz4").write_bytes(default_logo_lz4)
    shutil.copyfile(SPL / "native-handoff.h", output / "native-handoff.h")
    shutil.copyfile(SPL / "native-logo.h", output / "native-logo.h")
    shutil.copyfile(SPL / "native-display.h", output / "native-display.h")
    shutil.copyfile(SPL / "native-panel.h", output / "native-panel.h")
    shutil.copyfile(HERE / "lz4-stream.h", output / "lz4-stream.h")
    display = load_module("native_display_builder", HERE / "build-display.py")
    display_manifest = display.build(
        output, target, policy, generation,
        default_logo=dict(bytes=len(default_bmp), fnv=default_logo_fnv,
                          pixel_fnv=default_logo_pixel_fnv, lz4_bytes=len(default_logo_lz4)))
    if kernel_probes:
        subprocess.run([clang, "--target=aarch64-none-elf", "-c", str(HERE / "kernel-trace64.S"),
                        "-o", str(output / "trampoline.o")], check=True)
        (output / "native-trace-constants.h").write_text(
            f"#define BASEOS_KERNEL_BYTES {len(kernel)}u\n#define BASEOS_KERNEL_FNV 0x{fnv(kernel):08x}u\n")
        subprocess.run([clang, "--target=aarch64-none-elf", "-Os", "-mgeneral-regs-only", "-mstrict-align",
                        "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
                        "-fno-asynchronous-unwind-tables", "-I", str(output), "-c", str(HERE / "check-entry64.c"),
                        "-o", str(output / "check-entry.o")], check=True)
        (output / "trace.ld").write_text("ENTRY(kernel_trace)\nSECTIONS { .text 0 : { *(.text.entry) *(.text*) *(.rodata*) } /DISCARD/ : { *(.comment) *(.ARM.attributes) } }\n")
        subprocess.run([str(lld), "-T", str(output / "trace.ld"), "--image-base=0", "--oformat=binary",
                        str(output / "trampoline.o"), str(output / "check-entry.o"),
                        "-o", str(output / "trampoline.bin")], check=True, env=linker_env)
        trampoline = (output / "trampoline.bin").read_bytes()
        assert 0 < len(trampoline) <= 1024 and len(trampoline) % 4 == 0
        (output / "native-trampoline.inc").write_text(".word " + ",".join(hex(value) for value in struct.unpack(f"<{len(trampoline)//4}I", trampoline)) + "\n")
    sources = inputs[:4] + [HERE / "early-display.c"] + [lib / name for name in ("fdt.c", "fdt_ro.c", "fdt_rw.c", "fdt_wip.c", "fdt_check.c")]
    diagnostic_flags = ["-DBASEOS_NATIVE_DIAGNOSTIC=1"] if kernel_probes else []
    objects = []
    for source in sources:
        obj = output / (source.name + ".o")
        # Keep unaligned access limited to the kernel decoder; early-display benefits from -O2 with strict alignment.
        if source.name == "lz4-stream.c":
            tuning = ["-munaligned-access", "-O2"]
        elif source.name == "early-display.c":
            tuning = ["-mno-unaligned-access", "-O2"]
        else:
            tuning = ["-mno-unaligned-access", "-Os"]
        subprocess.run([clang, "--target=armv7a-none-eabi", "-march=armv7-a", "-marm", "-mfloat-abi=soft",
                        *tuning, "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                        "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-ffunction-sections", "-fdata-sections",
                        "-Wall", "-Wextra", "-Werror", "-I", str(shim), "-I", str(lib), "-I", str(output),
                        *diagnostic_flags,
                        "-c", str(source), "-o", str(obj)], check=True)
        objects.append(str(obj))
    script = output / "link.ld"
    script.write_text("""ENTRY(native_entry)
SECTIONS {
  .text 0x4a000000 : { *(.text.entry) *(.text*) *(.rodata*) *(.data*) }
  .bss (NOLOAD) : { . = ALIGN(8); __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); __bss_end = .; }
  ASSERT(__bss_end < 0x4a0e0000, "BL33 overlaps own stack")
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.ARM.attributes) }
}
""")
    command = [str(lld), "-T", str(script), "--gc-sections", "-Map=" + str(output / "loader.map"), *objects]
    subprocess.run(command + ["-o", str(output / "loader.elf")], check=True, env=linker_env)
    subprocess.run(command + ["--oformat=binary", "-o", str(output / "loader.bin")], check=True, env=linker_env)
    blob = bytearray((output / "loader.bin").read_bytes())
    match = re.search(r"^\s*([0-9a-f]+)\s+[0-9a-f]+\s+[0-9a-f]+\s+\d+\s+native_kernel_trampoline\s*$",
                      (output / "loader.map").read_text(), re.M)
    assert bool(match) == kernel_probes
    # Header data is retained for BL31 readers; the only entry instruction is ours.
    blob[4:0x640] = package[0x804:0xe40]
    blob += bytes(-len(blob) % 512)
    assert len(blob) <= 0xe0000
    (output / "loader.bin").write_bytes(blob)
    panel_streams = (output / "panel-streams.bin").read_bytes()
    firmware, regions = bytearray(), []
    for name, destination, payload in (("monitor", 0x48000000, toc["monitor"]),
                                        ("dtbo", 0x4a100000, toc["dtbo"]),
                                        ("dtb", 0x4a200000, toc["dtb"]),
                                        ("loader", 0x4a000000, bytes(blob)),
                                        ("panel-streams", 0x4a302000, panel_streams),
                                        ("logo-default", 0x4a304000, default_logo_lz4)):
        limit = 0x2000 if name == "panel-streams" else (0x10000 if name == "logo-default" else (0x40000 if name == "monitor" else 0x100000))
        assert len(payload) <= limit
        regions.append({"name": name, "offset": len(firmware), "bytes": len(payload), "destination": destination})
        firmware.extend(payload)
        firmware.extend(bytes(-len(firmware) % 512))
    assert len(firmware) <= 0x100000
    (output / "firmware.bin").write_bytes(firmware)
    with (output / "native-generated.h").open("a") as stream:
        stream.write(f"\n#define BASEOS_FIRMWARE_BYTES {len(firmware)}u\n"
                     f"#define BASEOS_FIRMWARE_FNV 0x{fnv(firmware):08x}u\n"
                     f"#define BASEOS_FIRMWARE_CRC32 0x{zlib.crc32(firmware) & 0xffffffff:08x}u\n"
                     "struct baseos_firmware_extent { unsigned int offset, bytes, destination; };\n"
                     f"static const struct baseos_firmware_extent baseos_firmware_extents[{len(regions)}] = {{\n" +
                     "".join(f"  {{{item['offset']}u, {item['bytes']}u, 0x{item['destination']:x}u}},\n" for item in regions) + "};\n")
    report = dict(policy, generation=generation.hex(), image_sha256=sha(image), image_bytes=len(image),
                  image_fnv=fnv(image), loader_sha256=sha(blob), loader_bytes=len(blob), loader_fnv=fnv(blob),
                  firmware_sha256=sha(firmware), firmware_bytes=len(firmware), firmware_fnv=fnv(firmware),
                  panel_streams_sha256=sha(panel_streams), panel_streams_bytes=len(panel_streams),
                  firmware_regions=regions, kernel_sha256=sha(kernel), libfdt_archive_sha256=PIN,
                  early_display_tables=display_manifest,
                  native_diagnostic=kernel_probes,
                  entry_checksum_witness=kernel_probes,
                  kernel_exception_witness=kernel_probes,
                  source_kernel_sha256=source_kernel_sha256,
                  source_monitor_sha256=source_monitor_sha256,
                  monitor_psci_probe=kernel_probes, kernel_initcall_probe=kernel_probes, monitor_sha256=sha(monitor),
                  kernel_dtb_source="prepared-toc1", kernel_dtb_sha256=sha(toc["dtb"]),
                  linux_dtb_sha256=sha(parts[4]), late_sdc1=True, image_cmdline=cmdline.decode(),
                  durable_install_eligible=False)
    if persistent or raw_capsule:
        report["source_boot0_sha256"] = sha(source_boot0)
        report["native_generated_header_sha256"] = sha((output / "native-generated.h").read_bytes())
        report["persistent_source_hashes"] = {
            str(path.relative_to(ROOT)): sha(path.read_bytes()) for path in inputs}
    if kernel_probes:
        report.update(kernel_smc_entry=int(match[1], 16), kernel_fault_vectors=0x4098d800, initcall_trace_gp=14)
    (output / "manifest.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({key: report[key] for key in ("target", "generation", "image_bytes", "loader_bytes",
                                                  "loader_sha256", "durable_install_eligible")}, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target")
    parser.add_argument("inventory", type=Path)
    parser.add_argument("output", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--raw-capsule", action="store_true", help="private outer-commit/inner-adopt generation")
    mode.add_argument("--persistent", action="store_true", help="bind the persistent RTC/SPL protocol; hardware acceptance still required")
    parser.add_argument("--kernel-probes", action="store_true", help="enable diagnostic kernel/monitor hooks and entry checksum")
    parser.add_argument("--single-cpu-diagnostic", action="store_true")
    args = parser.parse_args()
    if args.single_cpu_diagnostic and not args.kernel_probes:
        parser.error("--single-cpu-diagnostic requires --kernel-probes")
    build(args.target, args.inventory.resolve(), args.output.resolve(),
          single_cpu=args.single_cpu_diagnostic, kernel_probes=args.kernel_probes, persistent=args.persistent, raw_capsule=args.raw_capsule)
