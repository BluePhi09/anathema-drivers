# Metal test sources, saved from scratch folders

Written by another tool for the SSD trials of 2026-12-20 and copied here unchanged so that they are not lost. They load
libanametal.dylib privately (metal-local.h) without registering a system Metal device. window.m draws in a CAMetalLayer;
instrument.py makes the timing variant from it; writer.m and reader.m share an IOSurface between two processes (share.h);
memory.m checks shared to private copies; queue.mm is their queue test. They were built by scripts in
26C62-step40-evidence/gpu11..13, not by this tree. Native results are in the handoffs there.
