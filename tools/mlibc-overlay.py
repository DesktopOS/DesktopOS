#!/usr/bin/env python3

import argparse
import re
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


def overlay_posix_stdlib(source: str) -> str:
    """Resolve the links an absolute link target passes through in realpath().

    mlibc's realpath() replaced the path so far with an absolute link's target and went on from
    there, so a link in the target itself was left in the answer. A relative target was resolved,
    but joined to the components still to come without a slash when it was found inside another
    link's target. Both now go back on the queue of components to resolve: an absolute target from
    the root, a relative one from the link's directory, with the rest of the queue after it. More
    than 40 links in one path is ELOOP, where a loop of links used to queue forever. Worth sending
    upstream.

    strcoll_l and strxfrm_l are renamed for library/base/mlibc/collate.cpp; see rename_collation.

    mkdtemp() gives each try a random name, as overlay_internal_stdlib does for mkostemps(), and
    fails with EINVAL rather than stopping the program for a template shorter than its six X's.
    """
    start = source.find("\t\t\tif (path[0] == '/') {")
    end = source.find("\t\treturn 0;\n\t};", start)
    if (start < 0) or (end < 0):
        raise RuntimeError("mlibc overlay could not find realpath()'s link handling")
    replacement = """\t\t\tif (++followed > kMostLinks)
\t\t\t\treturn ELOOP;

\t\t\t// Undo the link's own component, or start again from the root for an absolute target.
\t\t\tsize_t skip = 0;
\t\t\tif (path[0] == '/') {
\t\t\t\twhile (skip < static_cast<size_t>(sz) && path[skip] == '/')
\t\t\t\t\tskip++;
\t\t\t\tresolv.resize(1);
\t\t\t\tresolv[0] = 0;
\t\t\t} else {
\t\t\t\tresolv.resize(rsz);
\t\t\t\tresolv[rsz - 1] = 0;
\t\t\t}

\t\t\t// The target's components come next, then what was still queued.
\t\t\tfrg::small_vector<char, PATH_MAX, MemoryAllocator> queued{getAllocator()};
\t\t\tfor (size_t i = skip; i < static_cast<size_t>(sz); i++)
\t\t\t\tqueued.push_back(path[i]);
\t\t\tif (ls < lnk.size() && lnk[ls]) {
\t\t\t\tqueued.push_back('/');
\t\t\t\tfor (size_t i = ls; i < lnk.size() && lnk[i]; i++)
\t\t\t\t\tqueued.push_back(lnk[i]);
\t\t\t}
\t\t\tqueued.push_back(0);
\t\t\tlnk.resize(queued.size());
\t\t\tmemcpy(lnk.data(), queued.data(), queued.size());
\t\t\tls = 0;

\t\t\tif(mlibc::globalConfig().debugPathResolution) {
\t\t\t\tmlibc::infoLogger() << "mlibc realpath(): Symlink queued, resolv: '"
\t\t\t\t\t<< resolv.data() << "' lnk: '" << lnk.data() << "'" << frg::endlog;
\t\t\t}
\t\t}

"""
    source = source[:start] + replacement + source[end:]

    # A loop of links would otherwise queue its targets forever.
    source = replace_counted(
        source,
        "\tauto process_segment = [&] (frg::string_view s_view) -> int {",
        "\tconstexpr int kMostLinks = 40;\n\tint followed = 0;\n"
        "\tauto process_segment = [&] (frg::string_view s_view) -> int {",
        1,
    )
    source = replace_counted(source, "\t__ensure(n >= 6);\n\tif(n < 6) {", "\tif(n < 6) {", 1)
    source = replace_counted(
        source,
        "\t// TODO: Do an exponential search.\n"
        "\tfor(size_t i = 0; i < 999999; i++) {\n"
        '\t\t__ensure(sprintf(pattern + (n - 6), "%06zu", i) == 6);\n'
        "\t\tif(int e = mlibc::sysdep_or_enosys<Mkdir>(pattern, S_IRWXU); !e) {",
        "\tfor(int attempt = 0; attempt < kTemporaryAttempts; attempt++) {\n"
        "\t\tif(int e = __desktop_temporaryName(pattern + (n - 6)); e) {\n"
        "\t\t\terrno = e;\n"
        "\t\t\treturn nullptr;\n"
        "\t\t}\n"
        "\t\tif(int e = mlibc::sysdep_or_enosys<Mkdir>(pattern, S_IRWXU); !e) {",
        1,
    )
    source = replace_counted(
        source,
        "char *mkdtemp(char *pattern) {",
        TEMPORARY_DECLARATIONS + "\nchar *mkdtemp(char *pattern) {",
        1,
    )
    return rename_collation(source, ["strcoll_l", "strxfrm_l"])


# library/base/mlibc/temporary.cpp's, and how many random names a template is given before EEXIST.
TEMPORARY_DECLARATIONS = """extern "C" int __desktop_temporaryName(char *letters);
static constexpr int kTemporaryAttempts = 100;
"""


def overlay_internal_stdlib(source: str) -> str:
    """Give each try of mkostemps(), which mkstemp() and tmpfile() call, a random name.

    Upstream counts up from 000000, so making the nth file in a directory takes n tries: Mojo's
    test of passing 512 files spent most of its time making them. Each try takes six random
    characters from __desktop_temporaryName (library/base/mlibc/temporary.cpp) instead, and after
    kTemporaryAttempts names that exist the call fails with EEXIST.
    """
    source = replace_counted(
        source,
        "\t// TODO: Do an exponential search.\n"
        "\tfor(size_t i = 0; i < 999999; i++) {\n"
        "\t\tchar sfx = pattern[n - suffixlen];\n"
        '\t\t__ensure(sprintf(pattern + (n - (6 + suffixlen)), "%06zu", i) == 6);\n'
        "\t\tpattern[n - suffixlen] = sfx;\n",
        "\tfor(int attempt = 0; attempt < kTemporaryAttempts; attempt++) {\n"
        "\t\tif(int e = __desktop_temporaryName(pattern + (n - (6 + suffixlen))); e)\n"
        "\t\t\treturn e;\n",
        1,
    )
    return replace_counted(source, "namespace mlibc {\n", TEMPORARY_DECLARATIONS + "\nnamespace mlibc {\n", 1)


def overlay_posix_signal(source: str) -> str:
    """Return sigwait()'s error number, as POSIX has it, rather than sigwaitinfo()'s -1.

    Upstream returns -1 on failure, which a caller comparing the result with an errno value reads as
    an unknown error. errno is left as the call found it. Worth sending upstream.
    """
    return replace_function(
        source,
        "int sigwait(const sigset_t *__restrict set, int *__restrict sig)",
        """int sigwait(const sigset_t *__restrict set, int *__restrict sig) {
\tint saved = errno;
\tint e = sigwaitinfo(set, nullptr);
\tif (e < 0) {
\t\te = errno;
\t\terrno = saved;
\t\treturn e;
\t}
\tif (sig)
\t\t*sig = e;
\treturn 0;
}""",
    )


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


def overlay_pthread(source: str) -> str:
    """Define pthread_getattr_np, which <pthread.h> declares for every option set but pthread.cpp
    defines only under the Linux option, and drop the line it logs on every call.

    The attributes it fills are complete here: the stack comes from the control block, or from the
    GetCurrentStackInfo sysdep for the first thread (library/base/mlibc/thread.cpp). Garbage
    collectors call it on each thread they attach, and every call would reach the debug port.
    """
    signature = "int pthread_getattr_np(pthread_t thread, pthread_attr_t *attr)"
    begin = source.find(signature)
    if begin < 0:
        raise RuntimeError("mlibc overlay could not find pthread_getattr_np")
    body = replace_function(source[begin:], signature, "")
    definition = source[begin : len(source) - len(body)]
    source = source[:begin] + body
    definition = replace_counted(
        definition,
        '\tmlibc::infoLogger() << "pthread_getattr_np(): Implementation is incomplete!" << frg::endlog;\n',
        "",
        1,
    )

    # After get_own_stackinfo, which it calls and which is outside the Linux option.
    anchor = "} // namespace\n\n#if __MLIBC_LINUX_OPTION\nint pthread_attr_getaffinity_np("
    return replace_counted(
        source, anchor, "} // namespace\n\n" + definition + "\n\n" + anchor[len("} // namespace\n\n") :], 1
    )


def overlay_threads(source: str) -> str:
    """Release control blocks, which upstream never does, report a failed creation, let a key's
    destructor give its key a new value, and take a free mutex without marking it contended.

    pthread_join and pthread_detach hand the block to __desktop_releaseThread, which frees it once
    the thread has also stopped; see library/base/mlibc/thread.cpp. thread_create frees the block
    when the stack or the thread cannot be made, and returns Clone's error rather than ignoring it.

    At thread exit, POSIX clears a key's value before calling its destructor, so a value the
    destructor sets stays for the next pass. Upstream clears it after the call, discarding it.
    Chromium's thread-local storage keeps its own key set to a marker that way while the
    destructors of keys after it run. Worth sending upstream.
    """
    source = replace_counted(
        source,
        "\t\t\t\tif (dtor) {\n\t\t\t\t\tdtor(v);\n\t\t\t\t\t(*self->localKeys)[i].value = nullptr;\n\t\t\t\t}\n",
        "\t\t\t\tif (dtor) {\n\t\t\t\t\t(*self->localKeys)[i].value = nullptr;\n\t\t\t\t\tdtor(v);\n\t\t\t\t}\n",
        1,
    )
    source = replace_counted(
        source,
        'extern "C" Tcb *__rtld_allocateTcb();\n',
        'extern "C" Tcb *__rtld_allocateTcb();\n'
        'extern "C" void __desktop_releaseTcb(void *tcb);\n'
        'extern "C" int __desktop_releaseThread(Tcb *tcb);\n',
        1,
    )
    source = replace_counted(
        source,
        "\tif (ret)\n\t\treturn ret;\n",
        "\tif (ret) {\n\t\t__desktop_releaseTcb(new_tcb);\n\t\treturn ret;\n\t}\n",
        1,
    )
    source = replace_counted(
        source,
        "\tsysdep_or_panic<Clone>(new_tcb, &tid, stack);\n",
        "\tif (int e = sysdep_or_panic<Clone>(new_tcb, &tid, stack)) {\n"
        "\t\t__desktop_releaseTcb(new_tcb);\n"
        "\t\treturn e;\n"
        "\t}\n",
        1,
    )
    source = replace_counted(
        source,
        "\t// FIXME: destroy tcb here, currently we leak it\n\n\treturn 0;\n",
        "\t// The block is freed once the thread has also stopped, which may be at once.\n"
        "\t__desktop_releaseThread(tcb);\n"
        "\treturn 0;\n",
        1,
    )
    # A mutex taken while free is recorded with only its owner, as mlibc's own FutexLock takes one,
    # so that unlocking it makes no system call: upstream set the waiters bit on every take, and so
    # woke the futex on every unlock (2.8% of a cold Chromium launch's samples on the laptop). A
    # thread that has waited for it takes it with the bit, since others may still be waiting; unlock
    # wakes every waiter, and one not yet asleep again sets the bit itself before it sleeps. Worth
    # sending upstream.
    source = replace_counted(
        source,
        "\tunsigned int expected = 0;\n\twhile(true) {\n\t\tif(!expected) {\n"
        "\t\t\t// Try to take the mutex here.\n"
        "\t\t\tif(__atomic_compare_exchange_n(&mutex->__mlibc_state,\n"
        "\t\t\t\t\t&expected, this_tid | __mlibc_mutex::mutex_waiters_bit, false,",
        "\tunsigned int expected = 0;\n\tbool waited = false;\n\twhile(true) {\n\t\tif(!expected) {\n"
        "\t\t\t// Try to take the mutex here.\n"
        "\t\t\tif(__atomic_compare_exchange_n(&mutex->__mlibc_state,\n"
        "\t\t\t\t\t&expected, this_tid | (waited ? __mlibc_mutex::mutex_waiters_bit : 0u), false,",
        1,
    )
    source = replace_counted(
        source,
        "\t\t\t\t// Opportunistically try to take the lock after we wake up.\n\t\t\t\texpected = 0;\n",
        "\t\t\t\t// Opportunistically try to take the lock after we wake up.\n"
        "\t\t\t\twaited = true;\n\t\t\t\texpected = 0;\n",
        1,
    )
    source = replace_function(
        source,
        "int thread_detach(struct __mlibc_thread_data *thread)",
        """int thread_detach(struct __mlibc_thread_data *thread) {
\treturn __desktop_releaseThread(reinterpret_cast<Tcb *>(thread));
}""",
    )
    return replace_counted(
        source,
        "\t// TODO: clean up thread resources when we are detached.\n",
        "\t// The ThreadExit sysdep queues this thread's control block and stack for release.\n",
        1,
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


def replace_counted(source: str, old: str, new: str, count: int) -> str:
    found = source.count(old)
    if found != count:
        raise RuntimeError(f"mlibc overlay expected {count} of {old!r} and found {found}")
    return source.replace(old, new)


# The C locale's wide classes, in the order of its _NL_CTYPE_EXTRA_MAP entries.
UNICODE_CLASSES = [
    "Upper",
    "Lower",
    "Alpha",
    "Digit",
    "Xdigit",
    "Space",
    "Print",
    "Graph",
    "Blank",
    "Cntrl",
    "Punct",
    "Alnum",
]


def overlay_locale_defaults(source: str) -> str:
    """Make the C locale UTF-8: its codeset, its longest character, and wide classes and case
    mappings over all of Unicode from the tables tools/unicode-tables.py generates.

    The byte tables behind isalpha() and toupper() stay ASCII, since a byte above 0x7f is part of
    a character rather than one. See library/text.md.
    """
    source = replace_counted(
        source, "#include <mlibc/locale.hpp>", '#include <mlibc/locale.hpp>\n#include "mlibc-unicode.h"', 1
    )

    # frg::span converts from frg::array only, so the generated arrays go by pointer and length.
    def table(name: str) -> str:
        return f"{{unicode::{name}, sizeof(unicode::{name}) / sizeof(uint32_t)}}"

    for name in UNICODE_CLASSES:
        source = replace_counted(source, f"{{cLocaleClass{name}}}", table(f"class_{name.lower()}"), 1)
    source = replace_counted(source, "{cLocaleMapToUpper}", table("map_toupper"), 1)
    source = replace_counted(source, "{cLocaleMapToLower}", table("map_tolower"), 1)
    source = replace_counted(
        source, "set(_NL_CTYPE_MB_CUR_MAX, uint32_t{1});", "set(_NL_CTYPE_MB_CUR_MAX, uint32_t{4});", 1
    )
    return replace_counted(source, '{"ANSI_X3.4-1968"}', '{"UTF-8"}', 12)


def overlay_locale(source: str) -> str:
    """Named locales from the system's archive, and UTF-8 only.

    The archive (library/locale.md#the-c-library) holds every category but LC_CTYPE and LC_COLLATE
    for each locale the region settings offer, under names such as de_DE and en_US@h23. A UTF-8
    name it has selects its categories, and the C locale's UTF-8 LC_CTYPE and LC_COLLATE (strcoll
    and its kin collate in ICU for a named locale; see library/base/mlibc/collate.cpp). A UTF-8
    name with the language C or POSIX, such as C.UTF-8, or one the archive lacks, as ssh may
    forward, selects the C locale's conventions under that name. Any other name fails, so a legacy
    code page can never be selected. setlocale() reports the name it was given.

    The archive is at /Desktop/Data/Locales rather than /usr/lib/locale. Upstream's C branch also
    names each category before copying the C locale's over it, which loses the name; the copy
    comes first here. And nl_langinfo() serves the era formats, which it reported missing.
    """
    helper = """
// Whether `name` is UTF-8: C or POSIX, or language[_territory].codeset[@modifier] with the UTF-8
// codeset, however it is spelled.
bool utf8LocaleName(frg::string_view name) {
	if (name == "C" || name == "POSIX")
		return true;
	auto codeset = std::get<2>(parseLocaleName(name));
	return codeset && normalizeCodeset(*codeset) == "utf8";
}

// Whether `name` names the C locale's conventions, as C.UTF-8 does.
bool cLocaleName(frg::string_view name) {
	auto language = std::get<0>(parseLocaleName(name));
	return language && (*language == "C" || *language == "POSIX");
}
"""
    source = replace_counted(
        source, "\n} // namespace\n\nnamespace mlibc {", helper + "\n} // namespace\n\nnamespace mlibc {", 1
    )
    source = replace_counted(
        source,
        """smarter::shared_ptr<file_window> localeArchive;
""",
        """struct archive_window {
	archive_window(void *base, size_t length) : base_{base}, length_{length} {}
	~archive_window() {
		mlibc::sysdep<VmUnmap>(base_, length_);
	}

	void *get() const {
		return base_;
	}

	size_t size() const {
		return length_;
	}

private:
	void *base_;
	size_t length_;
};

// The archive mapped, or null if it cannot be: a window of its own, since a file_window panics
// over a file that is not there, which a program's file view may well hide.
smarter::shared_ptr<archive_window> mapLocaleArchive(const char *path) {
	int fd;
	if (mlibc::sysdep<Open>(path, O_RDONLY, 0, &fd))
		return {};

	struct stat info;
	void *base = nullptr;
	bool mapped = !mlibc::sysdep_or_panic<Stat>(mlibc::fsfd_target::fd, fd, "", 0, &info)
			&& info.st_size
			&& !mlibc::sysdep<VmMap>(nullptr, info.st_size, PROT_READ, MAP_PRIVATE, fd, 0, &base);
	mlibc::sysdep<Close>(fd);
	if (!mapped)
		return {};

	return smarter::allocate_shared<archive_window>(getAllocator(), base, size_t(info.st_size));
}

smarter::shared_ptr<archive_window> localeArchive;
""",
        1,
    )
    source = replace_counted(
        source,
        """	struct stat info;
	if (mlibc::sysdep_or_enosys<Stat>(mlibc::fsfd_target::path, -1, "/usr/lib/locale/locale-archive", 0, &info))
		return;

	auto window = smarter::allocate_shared<file_window>(getAllocator(), "/usr/lib/locale/locale-archive");
	if (window->size() < sizeof(LocaleArchive::Header))
		return;
""",
        """	auto window = mapLocaleArchive("/Desktop/Data/Locales/locale-archive");
	if (!window || window->size() < sizeof(LocaleArchive::Header))
		return;
""",
        1,
    )
    signature = "bool applyCategory(int category, frg::string_view name, localeinfo *info) {"
    source = replace_counted(
        source,
        signature + '\n\tif (name == "C" || name == "POSIX") {',
        signature
        + """
	if (!utf8LocaleName(name))
		return false;
	if (!cLocaleName(name) && category != LC_CTYPE && category != LC_COLLATE) {
		openLocaleDatabase();
		if (findLocaleArchiveRecord(category, name, info))
			return true;
	}
	{""",
        1,
    )
    pattern = re.compile(
        r"(\t+)info->(\w+)\.localeName = frg::string\{name, getAllocator\(\)\};\n\t+info->\2 = cLocale\.\2;"
    )
    source, replaced = pattern.subn(
        lambda m: (
            f"{m[1]}info->{m[2]} = cLocale.{m[2]};\n"
            f"{m[1]}info->{m[2]}.localeName = frg::string{{name, getAllocator()}};"
        ),
        source,
    )
    if replaced != 12:
        raise RuntimeError(f"mlibc overlay expected 12 C categories and found {replaced}")
    source = replace_counted(
        source,
        """		if (cat_name == "POSIX" || cat_name == "C") {
			info->resetCategory(mlibc_cat);
		} else if (!findLocaleArchiveRecord(mlibc_cat, cat_name, info)) {
			error |= !findLocaleFileRecord(mlibc_cat, cat_name, info);
		}
""",
        "\t\terror |= !applyCategory(mlibc_cat, cat_name, info);\n",
        1,
    )
    return replace_counted(source, "case ABDAY_1 ... ALT_DIGITS:", "case ABDAY_1 ... ERA_T_FMT:", 1)


def overlay_setlocale(source: str) -> str:
    """With LANG unset or empty, setlocale(category, "") takes the system's locale rather than C.

    The Time service publishes it from the region settings, and library/base/mlibc/time.cpp reads
    it from the service's page; see library/locale.md#the-c-library.
    """
    source = replace_counted(
        source,
        "#include <frg/optional.hpp>\n",
        """#include <frg/optional.hpp>

namespace mlibc {
// The system's locale's name, or C.UTF-8 while it cannot be had; library/base/mlibc/time.cpp.
const char *systemLocale();
}
""",
        1,
    )
    return replace_counted(
        source,
        '\t\t\tauto lang = getenv("LANG");\n',
        '\t\t\tauto lang = getenv("LANG");\n'
        "\t\t\tif (!lang || !*lang)\n"
        "\t\t\t\tlang = const_cast<char *>(mlibc::systemLocale());\n",
        1,
    )


def rename_collation(source: str, names: list[str]) -> str:
    """Rename mlibc's collation functions __mlibc_*, hidden, for library/base/mlibc/collate.cpp,
    which collates in ICU for a named locale and calls these for the C locale."""
    for name in names:
        source, count = re.subn(
            rf"^(int|size_t) {name}\(",
            rf'extern "C" [[gnu::visibility("hidden")]] \1 __mlibc_{name}(',
            source,
            flags=re.M,
        )
        if count != 1:
            raise RuntimeError(f"mlibc overlay expected one definition of {name} and found {count}")
    return source


def overlay_file_io(source: str) -> str:
    """A failed fseek() leaves the stream's error indicator alone, as glibc and musl do, so a
    program that tries to rewind a pipe and then reads it to the end does not see a read error.
    POSIX sets the indicator only for errors reading or writing; fseek() reports its own through
    its result and errno."""
    for offset in ("seek_offset", "offset"):
        source = replace_counted(
            source,
            f"\t\tif(int e = io_seek({offset}, whence, &new_offset); e) {{\n"
            "\t\t\t__status_bits |= __MLIBC_ERROR_BIT;\n",
            f"\t\tif(int e = io_seek({offset}, whence, &new_offset); e) {{\n",
            1,
        )
    return source


def overlay_posix_file_io(source: str) -> str:
    """fdopen() fails with EBADF for a descriptor that is not open, as glibc's and musl's do, rather
    than returning a stream that fails on first use."""
    return replace_counted(
        source,
        "FILE *fdopen(int fd, const char *mode) {\n",
        "FILE *fdopen(int fd, const char *mode) {\n\tif (fcntl(fd, F_GETFD) < 0)\n\t\treturn nullptr;\n\n",
        1,
    )


def overlay_uio(source: str) -> str:
    """preadv() and pwritev(), which mlibc does not have. Each is one transfer through a buffer as large as the vectors
    together, as writev() is, since every transfer is a round trip to what serves the file."""
    source = replace_function(
        source,
        "ssize_t preadv(int, const struct iovec *, int, off_t)",
        """// The bytes the vectors hold together, or false for a total that does not fit the return value.
static bool total_of(const struct iovec *iovs, int iovc, size_t *total) {
\t*total = 0;
\tfor(int i = 0; i < iovc; i++) {
\t\tif(iovs[i].iov_len > SSIZE_MAX - *total)
\t\t\treturn false;
\t\t*total += iovs[i].iov_len;
\t}
\treturn iovc >= 0;
}

ssize_t preadv(int fd, const struct iovec *iovs, int iovc, off_t offset) {
\tsize_t total;
\tif(!total_of(iovs, iovc, &total)) {
\t\terrno = EINVAL;
\t\treturn -1;
\t}
\tif(iovc == 1)
\t\treturn pread(fd, iovs[0].iov_base, total, offset);

\tauto whole = static_cast<char *>(malloc(total ? total : 1));
\tif(!whole)
\t\treturn -1;
\tauto moved = pread(fd, whole, total, offset);
\tsize_t at = 0;
\tfor(int i = 0; moved > 0 && at < static_cast<size_t>(moved); i++) {
\t\tauto size = frg::min(iovs[i].iov_len, static_cast<size_t>(moved) - at);
\t\tif(size)
\t\t\tmemcpy(iovs[i].iov_base, whole + at, size);
\t\tat += size;
\t}
\tfree(whole);
\treturn moved;
}""",
    )
    return replace_function(
        source,
        "ssize_t pwritev(int, const struct iovec *, int, off_t)",
        """ssize_t pwritev(int fd, const struct iovec *iovs, int iovc, off_t offset) {
\tsize_t total;
\tif(!total_of(iovs, iovc, &total)) {
\t\terrno = EINVAL;
\t\treturn -1;
\t}
\tif(iovc == 1)
\t\treturn pwrite(fd, iovs[0].iov_base, total, offset);

\tauto whole = static_cast<char *>(malloc(total ? total : 1));
\tif(!whole)
\t\treturn -1;
\tsize_t at = 0;
\tfor(int i = 0; i < iovc; i++) {
\t\tif(iovs[i].iov_len)
\t\t\tmemcpy(whole + at, iovs[i].iov_base, iovs[i].iov_len);
\t\tat += iovs[i].iov_len;
\t}
\tauto moved = pwrite(fd, whole, total, offset);
\tfree(whole);
\treturn moved;
}""",
    )


def overlay_case_conversion(source: str, locale_type: str, locale: str, names: list[str]) -> str:
    """tolower_l() and toupper_l() map a byte through the locale's table, as tolower() and toupper()
    do, so a byte that is not a whole character, as every byte above 0x7f is in a UTF-8 locale,
    comes back unchanged. Upstream decodes the byte as a character and returns 0 when it is not one,
    so strncasecmp() and strcasecmp_l(), which compare through these, took two such bytes for the
    end of both strings, and "ß" sorted before "S". Worth sending upstream."""
    tables = {"tolower_l": "map_tolower", "toupper_l": "map_toupper"}
    for name in names:
        table = tables[name]
        source = replace_function(
            source,
            f"int {name}(int nc, {locale_type}loc)",
            f"""int {name}(int nc, {locale_type}loc) {{
\treturn nc >= -128 && nc < 256 ? {locale}->ctype.{table}()[nc + 128] : nc;
}}""",
        )
    return source


def overlay_getopt(source: str) -> str:
    """Reads each word of short options from its first letter. __optpos, the letter of the word at
    optind to read next, goes back to 1 whenever optind moves past the word: after its last letter,
    an argument in the same word, an absent optional argument or an unknown letter. Upstream leaves
    it where the word ended, so `-av -e ssh` read `-e` from its third byte. An unknown letter is
    reported in optopt, as POSIX says, rather than the word's first letter."""
    source = replace_counted(
        source,
        "\t\t\t\t\t\t}\n\t\t\t\t\t\toptind++;\n\t\t\t\t\t} else {\n",
        "\t\t\t\t\t\t}\n\t\t\t\t\t\toptind++;\n\t\t\t\t\t\t__optpos = 1;\n\t\t\t\t\t} else {\n",
        1,
    )
    source = replace_counted(
        source,
        "\t\t\t\t\t\t} else if(arg[i]) {\n\t\t\t\t\t\t\toptind++;\n",
        "\t\t\t\t\t\t} else if(arg[i]) {\n\t\t\t\t\t\t\toptind++;\n\t\t\t\t\t\t\t__optpos = 1;\n",
        1,
    )
    return replace_counted(
        source,
        "\t\t\t\t\toptopt = arg[1];\n"
        "\t\t\t\t\tif(opterr)\n"
        '\t\t\t\t\t\tfprintf(stderr, "%s is not a valid option.\\n", arg);\n'
        "\t\t\t\t\toptind++;\n",
        "\t\t\t\t\toptopt = arg[i];\n"
        "\t\t\t\t\tif(opterr)\n"
        '\t\t\t\t\t\tfprintf(stderr, "%s is not a valid option.\\n", arg);\n'
        "\t\t\t\t\toptind++;\n"
        "\t\t\t\t\t__optpos = 1;\n",
        1,
    )


def overlay_wchar(source: str) -> str:
    """wcwidth() from the generated tables, so the C library, the Terminal and every program
    count columns from one Unicode version. -1 exactly where iswprint() is false."""
    source = replace_counted(source, "#include <wchar.h>", '#include <wchar.h>\n#include "mlibc-unicode.h"', 1)
    return replace_function(
        source,
        "int wcwidth(wchar_t ucs)",
        """int wcwidth(wchar_t ucs) {
\tauto point = static_cast<uint32_t>(ucs);
\tsize_t low = 0;
\tsize_t high = sizeof(mlibc::unicode::widths) / sizeof(mlibc::unicode::widths[0]);
\twhile (low < high) {
\t\tauto middle = low + (high - low) / 2;
\t\tconst auto &range = mlibc::unicode::widths[middle];
\t\tif (point < range.first)
\t\t\thigh = middle;
\t\telse if (point > range.last)
\t\t\tlow = middle + 1;
\t\telse
\t\t\treturn range.columns;
\t}
\treturn point < 0x110000 ? 1 : -1;
}""",
    )


def overlay_mimalloc_alloc(source: str) -> str:
    signature = (
        "static mi_decl_forceinline mi_decl_restrict void* mi_page_malloc_zero(mi_theap_t* theap, mi_page_t* page, "
        "size_t size, size_t sample_countdown, bool zero, bool is_new, mi_page_t** ppage)\n{"
    )
    replacement = (
        signature
        + """
  if mi_unlikely(page == NULL) {
    const mi_singleton_align_t singleton_align = mi_singleton_align_none(zero, is_new);
    if (is_new) { return mi_malloc_generic_new(theap, size, singleton_align, ppage); }
    return _mi_malloc_generic(theap, size, singleton_align, ppage);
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
  const desktop::base::PublishedRegion* __page = nullptr;
  const auto* __files                         = desktop::base::fileOperations();
  if (__files && __files->systemRegion && !__files->systemRegion(&__page)) {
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
            "posix-stdlib",
            "internal-stdlib",
            "posix-signal",
            "netdb",
            "pwd",
            "grp",
            "spawn",
            "pthread",
            "threads",
            "rtld-main",
            "mimalloc-alloc",
            "mimalloc-alloc-aligned",
            "libcxx-tzdb",
            "locale-defaults",
            "locale",
            "setlocale",
            "string",
            "posix-string",
            "wchar",
            "file-io",
            "posix-file-io",
            "internal-ctype",
            "posix-ctype",
            "getopt",
            "uio",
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
    elif args.kind == "posix-stdlib":
        source = overlay_posix_stdlib(source)
    elif args.kind == "internal-stdlib":
        source = overlay_internal_stdlib(source)
    elif args.kind == "posix-signal":
        source = overlay_posix_signal(source)
    elif args.kind == "netdb":
        source = overlay_netdb(source)
    elif args.kind == "pwd":
        source = overlay_users(source, "/etc/passwd", "desktop_open_passwd")
    elif args.kind == "grp":
        source = overlay_users(source, "/etc/group", "desktop_open_group")
    elif args.kind == "spawn":
        source = overlay_spawn(source)
    elif args.kind == "pthread":
        source = overlay_pthread(source)
    elif args.kind == "threads":
        source = overlay_threads(source)
    elif args.kind == "rtld-main":
        source = overlay_rtld_main(source)
    elif args.kind == "mimalloc-alloc":
        source = overlay_mimalloc_alloc(source)
    elif args.kind == "mimalloc-alloc-aligned":
        source = overlay_mimalloc_alloc_aligned(source)
    elif args.kind == "libcxx-tzdb":
        source = overlay_libcxx_tzdb(source)
    elif args.kind == "locale-defaults":
        source = overlay_locale_defaults(source)
    elif args.kind == "locale":
        source = overlay_locale(source)
    elif args.kind == "setlocale":
        source = overlay_setlocale(source)
    elif args.kind == "string":
        source = rename_collation(source, ["strcoll", "strxfrm", "wcscoll", "wcsxfrm"])
        # llvm-libc's, which compare a vector at a time; see library/README.md#the-c-library.
        source = replace_function(source, "int memcmp(const void *a, const void *b, size_t size)", "")
        source = replace_function(source, "void *memchr(const void *s, int c, size_t size)", "")
    elif args.kind == "posix-string":
        source = rename_collation(source, ["wcscoll_l", "wcsxfrm_l"])
    elif args.kind == "wchar":
        source = overlay_wchar(source)
    elif args.kind == "file-io":
        source = overlay_file_io(source)
    elif args.kind == "internal-ctype":
        source = replace_counted(
            source, "#include <mlibc/ctype.hpp>\n", "#include <mlibc/ctype.hpp>\n#include <mlibc/locale.hpp>\n", 1
        )
        source = overlay_case_conversion(source, "localeinfo *", "loc", ["tolower_l"])
    elif args.kind == "posix-ctype":
        source = overlay_case_conversion(
            source, "locale_t ", "static_cast<mlibc::localeinfo *>(loc)", ["tolower_l", "toupper_l"]
        )
    elif args.kind == "posix-file-io":
        source = overlay_posix_file_io(source)
    elif args.kind == "getopt":
        source = overlay_getopt(source)
    elif args.kind == "uio":
        source = overlay_uio(source)
    args.output.write_text(source)


if __name__ == "__main__":
    main()
