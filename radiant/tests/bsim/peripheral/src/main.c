/* SPDX-License-Identifier: Apache-2.0 */
/* The peripheral image's bsim entry point: the test is chosen by -testid=. */

#include "bstests.h"

extern struct bst_test_list *periph_tests_install(struct bst_test_list *tests);

bst_test_install_t test_installers[] = {
	periph_tests_install,
	NULL,
};

int main(void)
{
	bst_main();
	return 0;
}
