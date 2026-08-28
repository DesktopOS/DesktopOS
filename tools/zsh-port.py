#!/usr/bin/env python3
"""Generate zsh's build headers and DesktopOS-patched source copies."""

import pathlib
import subprocess
import sys

CORE = [
    "builtin",
    "compat",
    "cond",
    "context",
    "exec",
    "glob",
    "hashtable",
    "hashnameddir",
    "hist",
    "init",
    "input",
    "jobs",
    "lex",
    "linklist",
    "loop",
    "math",
    "mem",
    "module",
    "options",
    "params",
    "parse",
    "pattern",
    "prompt",
    "signals",
    "signames",
    "sort",
    "string",
    "subst",
    "text",
    "utils",
    "openssh_bsd_setres_id",
    "main",
]


def generate_prototypes(source_root: pathlib.Path, source: pathlib.Path, logical_name: str) -> tuple[str, str]:
    result = subprocess.run(
        ["awk", "-f", str(source_root / "Src/makepro.awk"), str(source), "Src"],
        check=True,
        capture_output=True,
        text=True,
    )

    def select(kind: str) -> str:
        lines = ["/* Generated automatically */"]
        lines.extend(line[1:] for line in result.stdout.splitlines() if line.startswith(kind))
        return ("\n".join(lines) + "\n").replace(f"desktop-{logical_name}", logical_name)

    return select("E"), select("L")


def patched_exec(source: str) -> str:
    source = source.replace(
        "    /* This is nonzero if the command is a current shell procedure? */\n"
        "    is_cursh = (is_builtin || is_shfunc || nullexec || type >= WC_CURSH);",
        "    /* This is nonzero if the command is a current shell procedure? */\n"
        "    is_cursh = (is_builtin || is_shfunc || nullexec || type >= WC_CURSH);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    if ((how & Z_ASYNC) || input || output || (redir && nonempty(redir)) ||\n"
        "        type == WC_SUBSH) {\n"
        '        zerr("pipelines, redirections, background jobs and subshells are not supported");\n'
        "        lastval = 1;\n"
        "        return;\n"
        "    }\n"
        "#endif",
    )
    source = source.replace(
        "     (!is_cursh && (last1 != 1 || nsigtrapped || havefiles() ||\n\t\t\t    fdtable_flocks)))) {",
        "     (!is_cursh && (last1 != 1 || nsigtrapped || havefiles() ||\n"
        "\t\t\t    fdtable_flocks)\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                      && 0\n"
        "#endif\n"
        "                      ))) {",
    )
    source = source.replace(
        "    if (flags & BINF_CLEARENV)\n\tnewenvp = blank_env;\n\n"
        "    /*\n     * Note that we don't close fd's attached to process substitution",
        "    if (flags & BINF_CLEARENV)\n\tnewenvp = blank_env;\n\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "    {\n"
        "        char *command = findcmd(arg0, 1, defpath);\n"
        "        if (!command) {\n"
        '            zerr("command not found: %s", arg0);\n'
        "            lastval = 127;\n"
        "            return;\n"
        "        }\n"
        "        lastval = desktop_zsh_launch(unmeta(command), argv,\n"
        "                                     newenvp ? newenvp : environ);\n"
        "        return;\n"
        "    }\n"
        "#endif\n\n"
        "    /*\n     * Note that we don't close fd's attached to process substitution",
    )
    source = source.replace(
        "\t\t    if (forked)\n\t\t\taddflags |= ADDVAR_RESTORE;",
        "\t\t    if (forked\n#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                        || 1\n#endif\n                    )\n"
        "\t\t\taddflags |= ADDVAR_RESTORE;",
    )
    source = source.replace(
        "\t} else {\n\t    if (!subsh) {",
        "\t} else {\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "            LinkList desktop_restorelist = 0, desktop_removelist = 0;\n"
        "            if (varspc)\n"
        "                save_params(state, varspc, &desktop_restorelist,\n"
        "                            &desktop_removelist);\n"
        "#endif\n"
        "\t    if (!subsh) {",
    )
    source = source.replace(
        '\t\tif (!forked)\n\t\t    setiparam("SHLVL", --shlvl);',
        '#ifndef DESKTOPOS_NATIVE_SPAWN\n\t\tif (!forked)\n\t\t    setiparam("SHLVL", --shlvl);\n#endif',
    )
    source = source.replace(
        "\t\texecute(args, cflags, use_defpath);\n\t    } else",
        "\t\texecute(args, cflags, use_defpath);\n"
        "#ifdef DESKTOPOS_NATIVE_SPAWN\n"
        "                if (desktop_restorelist)\n"
        "                    restore_params(desktop_restorelist, desktop_removelist);\n"
        "#endif\n"
        "\t    } else",
    )
    return source


def module_header() -> str:
    epros = "\n".join(f'# include "{name}.epro"' for name in CORE[:-1])
    return f"""#ifndef have_zshQsmain_module
#define have_zshQsmain_module
#ifndef IMPORTING_MODULE_zshQsmain
# define boot_ boot_zshQsmain
# define cleanup_ cleanup_zshQsmain
# define features_ features_zshQsmain
# define enables_ enables_zshQsmain
# define setup_ setup_zshQsmain
# define finish_ finish_zshQsmain
#endif
#include "config.h"
#include "zsh_system.h"
#include "zsh.h"
#include "sigcount.h"
#include "signals.h"
#include "prototypes.h"
#include "hashtable.h"
#include "ztype.h"
#undef mod_import_variable
#undef mod_import_function
#define mod_import_function
#define mod_import_variable
{epros}
#undef mod_import_variable
#define mod_import_variable
#ifndef mod_export
# define mod_export
#endif
#endif
"""


BUILTINS = """/* linked-in known module `zsh/main' */
/* linked-in module `zsh/main' */
{
    extern int setup_zshQsmain _((Module));
    extern int boot_zshQsmain _((Module));
    extern int features_zshQsmain _((Module,char***));
    extern int enables_zshQsmain _((Module,int**));
    extern int cleanup_zshQsmain _((Module));
    extern int finish_zshQsmain _((Module));
    register_module("zsh/main", setup_zshQsmain, features_zshQsmain,
                    enables_zshQsmain, boot_zshQsmain, cleanup_zshQsmain,
                    finish_zshQsmain);
}
"""


def main() -> None:
    source_root = pathlib.Path(sys.argv[1])
    port_root = pathlib.Path(sys.argv[2])
    outputs = {pathlib.Path(value).name: pathlib.Path(value) for value in sys.argv[3:]}

    patched = {}
    for name in ("hashtable", "hashnameddir"):
        patched[name] = (
            (source_root / f"Src/{name}.c").read_text().replace('#include "../config.h"', '#include "config.h"')
        )
    patched["exec"] = patched_exec((source_root / "Src/exec.c").read_text())

    for name, contents in patched.items():
        outputs[f"desktop-{name}.c"].write_text(contents)

    for name in CORE:
        if name == "signames":
            source = port_root / "signames.c"
        elif name in patched:
            source = outputs[f"desktop-{name}.c"]
        else:
            source = source_root / f"Src/{name}.c"
        exported, local = generate_prototypes(source_root, source, name)
        outputs[f"{name}.epro"].write_text(exported)
        outputs[f"{name}.pro"].write_text(local)

    outputs["zsh.mdh"].write_text(module_header())
    outputs["sigcount.h"].write_text("#define SIGCOUNT 31\n")
    outputs["version.h"].write_text('#define ZSH_VERSION "5.9"\n')
    outputs["patchlevel.h"].write_text('#define ZSH_PATCHLEVEL "zsh-5.9-desktopos"\n')
    # GLOBAL_ZSHRC is what Src/init.c sources before an interactive shell's first prompt, and
    # only for an interactive one -- so `zsh -f -c` in the tests is unaffected by it. It is where
    # the toybox commands get their names; see tools/toybox-port.py.
    outputs["zshpaths.h"].write_text(
        '#define MODULE_DIR "/Desktop/Libraries/zsh"\n#define GLOBAL_ZSHRC "/Desktop/Configuration/zshrc"\n'
    )
    outputs["zshxmods.h"].write_text("")
    outputs["zshcurses.h"].write_text("")
    outputs["zshterm.h"].write_text("")
    outputs["bltinmods.list"].write_text(BUILTINS)


if __name__ == "__main__":
    main()
