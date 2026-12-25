/* port/x86/host_x86.h -- host.c for win_ui.c and vr_game.c */
#ifndef HOST_X86_H
#define HOST_X86_H
struct w2c_port;
int host_on(void);                                       /* a headset or a window shows this run; 0: X86_SIZE */
void host_start(void);
int host_open(u32 title, u32 *w, u32 *h);
void host_size(u32 *w, u32 *h);
int host_event(u32 *m, u32 *w, u32 *l);
u32 host_key(u32 vk);
void host_stay(int on);                                 /* on: the game goes on while nobody wears the headset */
void host_menu(int on);                                 /* a menu to click in is open: the headset shows where the hand points */
void host_show(u32 src, u32 w, u32 h, i32 stride, const i32 dst[4]);
/* port_host.h's imports, as host_linux/port_sdl.c and host_frame/vr.c have them: addresses in the program's memory */
typedef struct w2c_port *PortNone;
u32 w2c_port_window_open(PortNone, u32 w, u32 h, u32 title); void w2c_port_window_size(PortNone, u32 w, u32 h);
u32 w2c_port_present(PortNone, u32 src, u32 sw, u32 sh, u32 stride, u32 dx, u32 dy, u32 dw, u32 dh);
u32 w2c_port_poll_event(PortNone, u32 ev); u32 w2c_port_key_state(PortNone, u32 vk); u32 w2c_port_pad_read(PortNone, u32 index, u32 out);
u32 w2c_port_audio_open(PortNone, u32 rate, u32 channels); void w2c_port_audio_write(PortNone, u32 pcm, u32 n);
u64 w2c_port_audio_played(PortNone); void w2c_port_audio_close(PortNone);
u32 w2c_port_gpu_ready(PortNone); u32 w2c_port_gpu_card_ok(PortNone); u32 w2c_port_gpu_draw(PortNone, u32 f); void w2c_port_gpu_read(PortNone, u32 fb, u32 cover);
u32 w2c_port_gpu_present(PortNone, u32 card); u32 w2c_port_gpu_settle(PortNone, u32 s); u32 w2c_port_gpu_compose(PortNone, u32 c); u32 w2c_port_gpu_show(PortNone, u32 s);
u32 w2c_port_vr_on(PortNone); u32 w2c_port_vr_scene(PortNone, u32 f, u32 s); void w2c_port_vr_mask(PortNone, u32 mask, u32 stride, u32 shown3d, u32 clear); void w2c_port_vr_text(PortNone, u32 which, u32 at, u32 stride, const i32 rect[4]);
void vr_mario(const float feet[3]); int vr_first(void);       /* vr.c: goes with the next picture; 1: seen out of Mario's eyes */
void vr_none(void);                                      /* vr.c: the picture that comes now is no level's */
#endif
