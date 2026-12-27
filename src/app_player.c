#include <stdio.h>
#include <stdint.h>
#include <atari.h>
#include <conio.h>

#include "modplayer.h"
#include "mod_struct.h"
#include "mod_app.h"
#include "pokeymax.h"
#include "cop_player.h"

extern void vbi_install(void);
extern void vbi_remove(void);
extern unsigned char vbi_timer_enabled;

#define MOD_KEY_NONE  255
#define MOD_KEY_SPACE  33

static uint8_t on_copper;

static uint8_t key_read_clear(void)
{
    uint8_t k;
    k = PEEK(0x02FC);
    POKE(0x02FC, MOD_KEY_NONE);
    return k;
}

static void wait_vbi(void)
{
    uint8_t t;
    t = PEEK(RTCLOK);
    while (PEEK(RTCLOK) == t) ;
}

static void display_status(void)
{
    gotoxy(0,22);
    printf("Ord:%3d/%3d Row:%2d BPM:%3d Spd:%d  ",
           (int)((on_copper ? cop_now_order : mod.order_pos) + 1),
           (int)mod.song_length,
           (int)(on_copper ? cop_now_row : mod.row),
           (int)mod.bpm,
           (int)(on_copper ? cop_speed : mod.speed));
}

void app_player_run(void)
{
    uint8_t key;
    uint8_t paused = 0;

    printf("\nSPACE=pause  any key=stop\n\n");

    POKE(0x02FC, MOD_KEY_NONE);

    on_copper = (mod.timing_mode == MOD_TIMING_COPPER);
    if (on_copper) {
        cop_play();
    } else {
        app_player_start();
        vbi_timer_enabled = (mod.timing_mode == MOD_TIMING_TIMER);
        vbi_install();
    }

    while (mod.playing || paused) {
        display_status();

        (void)app_player_main_service();

        key = key_read_clear();
        if (key != MOD_KEY_NONE) {
            if (key == MOD_KEY_SPACE) {
                paused = (uint8_t)!paused;
                if (on_copper) cop_pause(paused);
                else           mod_pause();
                if (paused) printf("\nPAUSED\n");
                else        printf("\n");
            } else {
                break;
            }
        }

        wait_vbi();
    }

    if (on_copper) {
        cop_stop();
    } else {
        app_player_stop();
        vbi_remove();
    }

    printf("\nStopped.\n");
}
