exec(open('build/ed.py',encoding='utf8').read().split("sub('radiant")[0])
sub('radiant/port/trainer/trainer_main.c',[
('int main(void)\n{\n','''extern uint32_t _stack_low[], _stack_top[];
uint32_t depth_of[4], sp_aes = 0xFFFFFFFFu, sp_mul = 0xFFFFFFFFu;
static void __attribute__((noinline)) depth(uint8_t k, void (*f)(void))
{
	uint32_t *sp, irq, *q;
	__asm volatile("mv %0, sp" : "=r"(sp));
	__asm volatile("csrrci %0, mstatus, 8" : "=r"(irq) : : "memory");
	for (q = sp - 4; q >= _stack_low; q--) *(volatile uint32_t *)q = 0x5AA55AA5u;
	f();
	for (q = _stack_low; q < sp - 4 && *q == 0x5AA55AA5u; q++) {}
	if ((irq & 8u) != 0u) __asm volatile("csrsi mstatus, 8" : : : "memory");
	uint32_t d = (uint32_t)((uint8_t *)_stack_top - (uint8_t *)q);
	if (d > depth_of[k]) depth_of[k] = d;
}
static void f_poll(void) { (void)radiant_ant_poll(); }
static void f_equip(void) { equipment(radiant_radio_now()); }
void depth_print(void) { app_board_printf("depth poll %u equip %u aes %u mul %u\\r\\n", depth_of[0], depth_of[1], (uint32_t)_stack_top - sp_aes, (uint32_t)_stack_top - sp_mul); }

int main(void)
{
	uint32_t pass = 0u;
'''),
('		(void)radiant_ant_poll();\n		after','		if ((++pass & 3u) == 0u) depth(0, f_poll); else (void)radiant_ant_poll();\n		after'),
('		equipment(after);\n#if','		if ((pass & 15u) == 1u) depth(1, f_equip); else equipment(after);\n#if'),
])
T='	{ extern uint32_t %s; uint32_t sp; __asm volatile("mv %%0, sp" : "=r"(sp)); if (sp < %s) %s = sp; }\n'
sub('radiant/port/ble/ble_crypto.c',[('	uint8_t rcon = 1u;\n','	uint8_t rcon = 1u;\n'+T%(('sp_aes',)*3)),('	uint32_t t[9] = {0};\n	int64_t c;\n','	uint32_t t[9] = {0};\n	int64_t c;\n'+T%(('sp_mul',)*3))])
sub('radiant/port/ch572/ble_link.c',[('		sec.slowest = 0u;\n','		{ extern void depth_print(void); depth_print(); }\n		sec.slowest = 0u;\n')])
