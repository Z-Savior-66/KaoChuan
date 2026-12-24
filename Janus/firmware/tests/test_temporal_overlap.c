/* Including the real translation unit gives deterministic control of its clock
 * at uint32 wrap, without exporting a test-only clock API in firmware. */
#include "../User/state.c"
#include <stdio.h>

static int failures;
#define REQUIRE(test) do {if(!(test)){printf("FAIL line %d: %s\n",__LINE__,#test);failures++;}}while(0)
static void advance(unsigned ms){while(ms--)state_tick_1ms();}
static int key_down(uint8_t key){unsigned i;for(i=0;i<6;i++)if(g_inj.kbd_keys[i]==key)return 1;return 0;}

int main(void)
{
    uint8_t held[6]={6};
    state_init();g_now_ms=100;
    state_inj_click(BTN_L,25);advance(10);state_inj_click(BTN_R,30);
    advance(15);REQUIRE(g_inj.btn_mask==BTN_R);
    advance(15);REQUIRE(g_inj.btn_mask==0);

    state_init();state_inj_set_buttons(BTN_L);state_inj_click(BTN_L,5);advance(5);
    REQUIRE(g_inj.btn_mask==BTN_L);
    state_init();state_inj_click(BTN_L,5);state_inj_set_buttons(BTN_L);advance(5);
    REQUIRE(g_inj.btn_mask==BTN_L);

    state_init();g_now_ms=100;
    state_inj_tap(2,4,20);advance(10);state_inj_tap(1,5,30);
    advance(10);REQUIRE(!key_down(4) && key_down(5) && g_inj.kbd_mod==1);
    advance(20);REQUIRE(!key_down(4) && !key_down(5) && g_inj.kbd_mod==0);

    state_init();state_inj_set_keyboard(2,held);state_inj_tap(2,4,5);advance(5);
    REQUIRE(key_down(6) && !key_down(4) && g_inj.kbd_mod==2);
    state_init();state_inj_tap(2,6,5);state_inj_set_keyboard(2,held);advance(5);
    REQUIRE(key_down(6) && g_inj.kbd_mod==2);

    state_init();g_now_ms=UINT32_MAX-2u;
    state_inj_click(BTN_L,3);state_inj_tap(2,4,4);
    advance(2);REQUIRE(g_inj.btn_mask==BTN_L && key_down(4));
    advance(1);REQUIRE(g_inj.btn_mask==0 && key_down(4));
    advance(1);REQUIRE(!key_down(4) && g_inj.kbd_mod==0);

    state_init();state_inj_set_buttons(BTN_L);
    {unsigned i;for(i=0;i<BTN_HOLD_GUARD_MS+5u;i++){state_inj_click(BTN_R,2);advance(1);}}
    REQUIRE(!(g_inj.btn_mask & BTN_L));
    REQUIRE(g_inj.btn_mask & BTN_R);
    advance(2);REQUIRE(g_inj.btn_mask==0);

    state_init();state_inj_click(BTN_L,10);state_inj_click(BTN_R,20);
    state_inj_set_button(BTN_L,0);REQUIRE(g_inj.btn_mask==BTN_R);
    advance(20);REQUIRE(g_inj.btn_mask==0);

    state_init();REQUIRE(state_inj_tap(2,4,10));advance(5);
    REQUIRE(state_inj_tap(2,5,10));advance(5);
    REQUIRE(!key_down(4) && key_down(5) && g_inj.kbd_mod==2);
    advance(5);REQUIRE(!key_down(5) && !g_inj.kbd_mod);

    state_init();REQUIRE(state_inj_tap(2,4,10));
    REQUIRE(state_inj_set_key(4,1));advance(10);
    REQUIRE(key_down(4) && !g_inj.kbd_mod);
    REQUIRE(state_inj_set_key(4,0));REQUIRE(!key_down(4));

    state_init();
    {unsigned i;for(i=4;i<10;i++)REQUIRE(state_inj_tap(0,(uint8_t)i,10));}
    REQUIRE(!state_inj_tap(0,10,10));REQUIRE(!state_inj_set_key(10,1));
    advance(10);REQUIRE(state_inj_set_key(10,1));REQUIRE(key_down(10));

    printf("temporal overlap failures: %d\n",failures);
    return failures!=0;
}
