#!/usr/bin/env python3

import argparse
from pathlib import Path


def replace_function(source: str, signature: str, replacement: str) -> str:
    start = source.find(signature)
    if start < 0:
        raise RuntimeError(f"mlibc overlay could not find {signature!r}")

    opening = source.find("{", start + len(signature))
    if opening < 0:
        raise RuntimeError(f"mlibc overlay found no body for {signature!r}")

    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[:start] + replacement.rstrip() + source[index + 1 :]

    raise RuntimeError(f"mlibc overlay found an unterminated body for {signature!r}")


def overlay_stdlib(source: str) -> str:
    source = replace_function(
        source,
        "void *malloc(size_t size)",
        """void *malloc(size_t size) {
\tauto pointer = getAllocator().allocate(size);
\tif(!pointer)
\t\terrno = ENOMEM;
\treturn pointer;
}""",
    )
    source = replace_function(
        source,
        "void *realloc(void *ptr, size_t size)",
        """void *realloc(void *ptr, size_t size) {
\tauto pointer = getAllocator().reallocate(ptr, size);
\tif(!pointer)
\t\terrno = ENOMEM;
\treturn pointer;
}""",
    )
    source = replace_function(
        source,
        "void *aligned_alloc(size_t alignment, size_t size)",
        """void *aligned_alloc(size_t alignment, size_t size) {
\tif(!alignment || (alignment & (alignment - 1)) || (size & (alignment - 1))) {
\t\terrno = EINVAL;
\t\treturn nullptr;
\t}
\tif(alignment < sizeof(void *))
\t\talignment = sizeof(void *);
\tauto pointer = getAllocator().allocate_aligned(size, alignment);
\tif(!pointer)
\t\terrno = ENOMEM;
\treturn pointer;
}""",
    )
    source = replace_function(
        source,
        "void *calloc(size_t count, size_t size)",
        """void *calloc(size_t count, size_t size) {
\tif(size && count > (SIZE_MAX / size)) {
\t\terrno = ENOMEM;
\t\treturn nullptr;
\t}
\tauto pointer = getAllocator().allocate_zeroed(count, size);
\tif(!pointer)
\t\terrno = ENOMEM;
\treturn pointer;
}""",
    )
    return replace_function(
        source,
        "int posix_memalign(void **out, size_t align, size_t size)",
        """int posix_memalign(void **out, size_t align, size_t size) {
\tif(align < sizeof(void *) || (align & (align - 1)))
\t\treturn EINVAL;
\tauto pointer = getAllocator().allocate_aligned(size, align);
\tif(!pointer)
\t\treturn ENOMEM;
\t*out = pointer;
\treturn 0;
}""",
    )


def overlay_unistd(source: str) -> str:
    """Answer _PC_PATH_MAX from pathconf() and fpathconf().

    mlibc knows _PC_NAME_MAX and _PC_FILESIZEBITS and fails every other query with EINVAL.
    libc++'s std::filesystem::current_path() asks for _PC_PATH_MAX on any platform that is not
    glibc, Apple or Windows, and reports the EINVAL rather than falling back, so current_path()
    and everything built on it -- absolute(), and the relative() that calls it -- fail outright.

    PATH_MAX is a fixed limit here, so the answer is that constant. Worth sending upstream.
    """
    body = """ {
	switch (name) {
	case _PC_NAME_MAX:
		return NAME_MAX;
	case _PC_FILESIZEBITS:
		return FILESIZEBITS;
	case _PC_PATH_MAX:
		return PATH_MAX;
	default:
		mlibc::infoLogger() << "missing %s() entry " << name << frg::endlog;
		errno = EINVAL;
		return -1;
	}
}"""

    for signature, name in (
        ("long fpathconf(int, int name)", "fpathconf"),
        ("long pathconf(const char *, int name)", "pathconf"),
    ):
        source = replace_function(source, signature, signature + (body % name))

    return source


def overlay_netdb(source: str) -> str:
    """Ask only for IPv4 addresses in gethostbyname().

    gethostbyname() returns addresses of one family, and its callers predate IPv6 and copy four bytes from each. mlibc
    asks for both families and keeps whichever comes first, which is IPv6 wherever the resolver prefers it.
    """
    call = "ret = mlibc::lookup_name_dns(buf, name, canon, AF_UNSPEC);"
    if source.count(call) != 1:
        raise RuntimeError("mlibc overlay could not find gethostbyname's DNS lookup")
    hosts = "if ((ret = mlibc::lookup_name_hosts(buf, name, canon, AF_UNSPEC)) <= 0)"
    if source.count(hosts) != 1:
        raise RuntimeError("mlibc overlay could not find gethostbyname's hosts lookup")
    source = source.replace(call, call.replace("AF_UNSPEC", "AF_INET"))
    return source.replace(hosts, hosts.replace("AF_UNSPEC", "AF_INET"))


def overlay_users(source: str, path: str, opener: str) -> str:
    """Read the user or group database from library/base/mlibc/users.cpp rather than /etc.

    There is no /etc. The database is built into the C library, and mlibc's parsing of it is kept.
    """
    call = f'fopen("{path}", "r")'
    if call not in source:
        raise RuntimeError(f"mlibc overlay could not find the open of {path}")
    include = "#include <stdio.h>\n"
    if include not in source:
        raise RuntimeError(f"mlibc overlay could not find stdio.h in the reader of {path}")
    declaration = f"namespace mlibc {{ FILE *{opener}(); }}\n"
    source = source.replace(include, include + declaration, 1)
    return source.replace(call, f"mlibc::{opener}()")


def overlay_spawn(source: str) -> str:
    """Start children through the Loader rather than by forking: see library/base/mlibc/spawn.cpp."""
    signature = "int posix_spawn_impl(pid_t *__restrict res, const char *__restrict path,"
    declaration = """namespace mlibc {
int desktop_spawn(pid_t *, const char *, const posix_spawn_file_actions_t *,
\t\tconst posix_spawnattr_t *, char *const[], char *const[]);
}
"""
    include = "#include <unistd.h>\n"
    if include not in source:
        raise RuntimeError("mlibc overlay could not find unistd.h in spawn.cpp")
    source = source.replace(include, include + declaration, 1)
    # The forking child() is left unused.
    source = source.replace("int child(void *args_vp) {", "[[maybe_unused]] int child(void *args_vp) {", 1)
    return replace_function(
        source,
        signature,
        """int posix_spawn_impl(pid_t *__restrict res, const char *__restrict path,
\t\tconst posix_spawn_file_actions_t *file_actions,
\t\tconst posix_spawnattr_t *__restrict attrs,
\t\tchar *const argv[], char *const envp[],
\t\tint (*)(const char *, char *const [], char *const [])) {
\treturn mlibc::desktop_spawn(res, path, file_actions, attrs, argv, envp);
}""",
    )


def overlay_rtld_main(source: str) -> str:
    declaration = "static constinit Tcb earlyTcb{};"
    replacement = """alignas(64) static constinit unsigned char earlyTcbStorage[8192 + sizeof(Tcb)]{};
Tcb *const earlyTcb = reinterpret_cast<Tcb *>(earlyTcbStorage + 4096);"""
    if source.count(declaration) != 1:
        raise RuntimeError("mlibc overlay could not find the early TCB")
    source = source.replace(declaration, replacement)
    source = source.replace("earlyTcb.", "earlyTcb->")
    source = source.replace("&earlyTcb", "earlyTcb")
    return source


def overlay_mimalloc_prim(source: str) -> str:
    declaration = """static inline mi_threadid_t _mi_prim_thread_id(void) mi_attr_noexcept {
  const mi_threadid_t tid = __mi_prim_thread_id();
  mi_assert_internal(tid > 1);
  mi_assert_internal((tid & MI_PAGE_FLAG_MASK) == 0);  // bottom 2 bits are clear?
  return tid;
}"""
    replacement = "#if !defined(MI_PRIM_THREAD_ID)\n" + declaration + "\n#endif"
    if source.count(declaration) != 1:
        raise RuntimeError("mimalloc overlay could not find the default thread ID wrapper")
    return source.replace(declaration, replacement)


def overlay_mimalloc_alloc(source: str) -> str:
    signature = (
        "static mi_decl_forceinline void* mi_page_malloc_zero(mi_theap_t* theap, mi_page_t* page, "
        "size_t size, bool zero, size_t* usable) mi_attr_noexcept\n{"
    )
    replacement = (
        signature
        + """
  if mi_unlikely(page == NULL) {
    return _mi_malloc_generic(theap, size, (zero ? 1 : 0), usable);
  }"""
    )
    if source.count(signature) != 1:
        raise RuntimeError("mimalloc overlay could not find the small allocation fast path")
    return source.replace(signature, replacement)


def overlay_mimalloc_alloc_aligned(source: str) -> str:
    condition = "if mi_likely(page->free != NULL)"
    if source.count(condition) != 1:
        raise RuntimeError("mimalloc overlay could not find the aligned allocation fast path")
    return source.replace(condition, "if mi_likely(page != NULL && page->free != NULL)")


def overlay_libcxx_tzdb(source: str) -> str:
    """libc++'s time zone database: the installed copy, and the system's zone as the Time service
    publishes it in place of /etc/localtime and /etc/timezone. See services/time.md."""
    source = replace_function(
        source,
        "[[gnu::weak]] string_view __libcpp_tzdb_directory()",
        """[[gnu::weak]] string_view __libcpp_tzdb_directory() { return "/Desktop/Data/Zoneinfo/"; }""",
    )
    source = replace_function(
        source,
        "[[nodiscard]] static string __current_zone_etc_localtime()",
        """// The zone the Time service publishes, copied from its page under the page's sequence count, or
// UTC while the page cannot be had.
[[nodiscard]] static string __current_zone_system() {
  const desktop::base::PublishedZone* __page = nullptr;
  const auto* __files                         = desktop::base::fileOperations();
  if (__files && __files->systemZone && !__files->systemZone(&__page)) {
    for (int __attempt = 0; __attempt < 1000; ++__attempt) {
      auto __sequence = __atomic_load_n(&__page->sequence, __ATOMIC_ACQUIRE);
      char __name[sizeof(__page->name)];
      __builtin_memcpy(__name, __page->name, sizeof(__name));
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      if (!(__sequence & 1) && __atomic_load_n(&__page->sequence, __ATOMIC_RELAXED) == __sequence) {
        __name[sizeof(__name) - 1] = '\\0';
        return __name;
      }
    }
  }
  return "UTC";
}""",
    )
    source = replace_function(source, "[[nodiscard]] static string __current_zone_etc_timezone()", "")
    old = """  __name = chrono::__current_zone_etc_localtime();
  if (__name.empty())
    __name = chrono::__current_zone_etc_timezone();
"""
    if source.count(old) != 1:
        raise RuntimeError("libc++ tzdb overlay could not find the current zone's fallbacks")
    source = source.replace(old, "  __name = chrono::__current_zone_system();\n")
    include = '#include "include/tzdb/time_zone_private.h"'
    if source.count(include) != 1:
        raise RuntimeError("libc++ tzdb overlay could not find its includes")
    return source.replace(include, "#include <base/files.h>\n" + include)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "kind",
        choices=[
            "stdlib",
            "unistd",
            "netdb",
            "pwd",
            "grp",
            "spawn",
            "rtld-main",
            "mimalloc-prim",
            "mimalloc-alloc",
            "mimalloc-alloc-aligned",
            "libcxx-tzdb",
        ],
    )
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()

    source = args.input.read_text()
    if args.kind == "stdlib":
        source = overlay_stdlib(source)
    elif args.kind == "unistd":
        source = overlay_unistd(source)
    elif args.kind == "netdb":
        source = overlay_netdb(source)
    elif args.kind == "pwd":
        source = overlay_users(source, "/etc/passwd", "desktop_open_passwd")
    elif args.kind == "grp":
        source = overlay_users(source, "/etc/group", "desktop_open_group")
    elif args.kind == "spawn":
        source = overlay_spawn(source)
    elif args.kind == "rtld-main":
        source = overlay_rtld_main(source)
    elif args.kind == "mimalloc-prim":
        source = overlay_mimalloc_prim(source)
    elif args.kind == "mimalloc-alloc":
        source = overlay_mimalloc_alloc(source)
    elif args.kind == "mimalloc-alloc-aligned":
        source = overlay_mimalloc_alloc_aligned(source)
    elif args.kind == "libcxx-tzdb":
        source = overlay_libcxx_tzdb(source)
    args.output.write_text(source)


if __name__ == "__main__":
    main()
