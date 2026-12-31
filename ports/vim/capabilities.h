// What services/terminal.md#screen-operations describes that Vim's own table for xterm leaves to a
// termcap library. Included in that table by the copy of term.c, in place of its entry for the
// mouse, whose format only terminfo can fill in.
// clang-format off
{(int)KS_TI, "\033[?1049h"},  // to the alternate screen
{(int)KS_TE, "\033[?1049l"},  // and back
{(int)KS_CCO, "256"},
{(int)KS_CAF, "\033[3%dm"},  // term_color() has the forms for a color past the eighth
{(int)KS_CAB, "\033[4%dm"},
{(int)KS_OP, "\033[39;49m"},
{(int)KS_SO, "\033[7m"},
{(int)KS_SE, "\033[27m"},
{(int)KS_CZH, "\033[3m"},  // italic
{(int)KS_CZR, "\033[23m"},
{(int)KS_UCS, "\033[4:3m"},  // curly underline
{(int)KS_UCE, "\033[24m"},
{(int)KS_CXM, "\033[?1006;1000h"},  // the mouse; the copy of term_enable_mouse() has how it ends
{(int)KS_CSI, "\033[6 q"},  // the cursor a bar to insert,
{(int)KS_CSR, "\033[4 q"},  // a line to replace
{(int)KS_CEI, "\033[2 q"},  // and a block otherwise
