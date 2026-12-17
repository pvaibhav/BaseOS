/* H700 first-handoff timing CLI.
 * Output: legacy BOOTTIME centiseconds, pre/raw-post/combined seconds.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include "boot-clock.h"

int main(void)
{
	struct baseos_boot_clock clk;
	if (baseos_read_boot_clock(&clk) != 0)
		return 1;
	printf("%s %s %s %s\n", clk.legacy, clk.pre, clk.post, clk.total);
	return fflush(stdout) == 0 ? 0 : 1;
}
