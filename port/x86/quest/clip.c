/* port/x86/quest/clip.c -- shortcut: no clipboard on Android, it is only reachable through Java; when the launcher needs it */
void clip_put(const char *s) { (void)s; }
int clip_get(char *to, int room) { (void)to; (void)room; return 0; }
