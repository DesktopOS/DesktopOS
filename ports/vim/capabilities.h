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
