"""Usuwa z gotowego programu ścieżki z komputera (np. nazwę użytkownika)."""
import os

Import("env")  # noqa: F821

flags = []
for path, name in (
    (env.subst("$PROJECT_PACKAGES_DIR"), "pkg"),  # noqa: F821
    (env.subst("$PROJECT_DIR"), "gw"),  # noqa: F821
    (os.path.expanduser("~"), "home"),
):
    for p in {path, path.replace("\\", "/")}:
        flags.append("-ffile-prefix-map=%s=%s" % (p, name))
# przy kilku pasujących wygrywa ostatni, więc najdłuższe na końcu; kolejność
# musi być zawsze ta sama, inaczej każda kompilacja zaczyna się od zera
flags.sort(key=lambda f: (len(f), f))
env.Append(CCFLAGS=flags)  # noqa: F821
