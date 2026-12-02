#ifndef FILEMAN_H
#define FILEMAN_H

// View-only /k file manager window. Opening is shared by the dock, the
// `files` shell command and any future launcher.
int  fileman_win(void);
void fileman_open(void);
void fileman_close(void);
void fileman_poll(void);
void fileman_click(int x, int y);   // content-surface coordinates
void fileman_key(char c);
void fileman_wheel(int notches);

#endif
