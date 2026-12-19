/* SPDX-License-Identifier: Apache-2.0 */
/* The central image's bsim entry point: the test is chosen by -testid=. */

#include "bstests.h"

extern struct bst_test_list *central_tests_install(struct bst_test_list *tests);
#if !defined(CONFIG_RADIANT_BLE_CENTRAL)
extern struct bst_test_list *central_ecomp_tests_install(struct bst_test_list *tests);
#endif

bst_test_install_t test_installers[] = {
	central_tests_install,
#if !defined(CONFIG_RADIANT_BLE_CENTRAL)
	central_ecomp_tests_install,
#endif
	NULL,
};

int main(void)
{
	bst_main();
	return 0;
}
