"""Regenerates logarc.cbp from the source tree. Run after adding files."""
import glob

LIB = sorted(glob.glob("src/*.cpp"))
HEADERS = sorted(glob.glob("include/logarc/*.hpp"))
RELEASE = ["-O2"]
DEBUG = ["-g", "-O0", "-D_GLIBCXX_DEBUG"]
TARGETS = [  # name, output, sources, flags, uses library
    ("logarc", "bin/Release/logarc", ["apps/logarc_main.cpp"], RELEASE, True),
    ("tests", "bin/Release/logarc_tests", ["tests/test_main.cpp"], RELEASE, True),
    ("tests-debug", "bin/Debug/logarc_tests", ["tests/test_main.cpp"], DEBUG, True),
    ("bench", "bin/Release/logarc_bench", ["bench/bench_main.cpp"], RELEASE, True),
    ("prepare-data", "bin/Release/prepare_hdfs", ["apps/prepare_hdfs_main.cpp"], RELEASE, False),
]
o = ['<?xml version="1.0" encoding="UTF-8" standalone="yes" ?>', "<CodeBlocks_project_file>",
     '\t<FileVersion major="1" minor="6" />', "\t<Project>", '\t\t<Option title="logarc" />',
     '\t\t<Option pch_mode="2" />', '\t\t<Option compiler="gcc" />', "\t\t<Build>"]
for name, out, _, flags, _ in TARGETS:
    o += [f'\t\t\t<Target title="{name}">',
          f'\t\t\t\t<Option output="{out}" prefix_auto="1" extension_auto="1" />',
          '\t\t\t\t<Option working_dir="." />',
          f'\t\t\t\t<Option object_output="obj/{name}/" />', '\t\t\t\t<Option type="1" />',
          '\t\t\t\t<Option compiler="gcc" />', "\t\t\t\t<Compiler>"]
    o += [f'\t\t\t\t\t<Add option="{f}" />' for f in flags]
    o += ["\t\t\t\t</Compiler>"]
    if name != "tests-debug":
        o += ["\t\t\t\t<Linker>", '\t\t\t\t\t<Add option="-s" />', "\t\t\t\t</Linker>"]
    o += ["\t\t\t</Target>"]
o += ["\t\t</Build>", "\t\t<Compiler>"]
o += [f'\t\t\t<Add option="{f}" />' for f in ["-std=c++17", "-Wall", "-Wextra"]]
o += ['\t\t\t<Add directory="include" />', "\t\t</Compiler>", "\t\t<Linker>", '\t\t\t<Add option="-static" />', "\t\t</Linker>"]
units = {}
for name, _, srcs, _, lib in TARGETS:
    for s in srcs + (LIB if lib else []):
        units.setdefault(s, []).append(name)
for f in sorted(list(units) + HEADERS):
    if f in units:
        o += [f'\t\t<Unit filename="{f}">'] + [f'\t\t\t<Option target="{t}" />' for t in units[f]] + ["\t\t</Unit>"]
    else:
        o += [f'\t\t<Unit filename="{f}" />']
o += ["\t\t<Extensions />", "\t</Project>", "</CodeBlocks_project_file>", ""]
open("logarc.cbp", "w", newline="\n").write("\n".join(o))
