import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[2]
source = root / "Telegram" / "SourceFiles"
with tempfile.TemporaryDirectory(prefix="teleforge-exact-presence-") as directory:
    temporary = pathlib.Path(directory)
    sqlite = temporary / "sqlite.o"
    binary = temporary / "test"
    subprocess.run([
        "gcc", "-O0", "-c", str(source / "tfc/libs/sqlite/sqlite3.c"),
        "-o", str(sqlite),
    ], check=True)
    subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
        "-I", str(source), str(root / "tests/exact-presence/main.cpp"),
        str(source / "tfc/features/spy/exact_presence_store.cpp"), str(sqlite),
        "-ldl", "-o", str(binary),
    ], check=True)
    subprocess.run([str(binary), str(temporary / "test.sqlite")], check=True)
    print("Exact presence storage tests passed")
