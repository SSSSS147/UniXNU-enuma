#!/usr/bin/env python3
"""Build the enabled Data-store RamBlock archive from the core pre-state."""

import argparse
import importlib.util
import os
from pathlib import Path
import runpy
import shlex
import shutil
import sys


DEVICE = Path(__file__).resolve().parents[2]
STORE = DEVICE / "candidates/enuma-data-store-20261201"
CORE_RAMBLOCK = "d5c3254d6837d4b8d90fe315a7b6932c77e9d12fda2ed039af44f29a3120d849"
CORE_RAMBLOCK_ARCHIVE = "447a0a6b32c0e542615778478bfab25f3fca07958fb5a87ba7014b032eaaba4a"


def load_core():
    path = DEVICE / "scripts/enuma-core-node-20261202.py"
    spec = importlib.util.spec_from_file_location("enuma_core_node", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def patch_persist_overlay(text, replace_once):
    text = replace_once(
        text,
        "    if (!ops.write (1, static_cast<uint32_t> (bb), bitmap)) return Open::Failed;\n",
        "    uint8_t marker[kBlock] = {};\n"
        "    memcpy (marker, \"SHNGRST!\", 8);\n"
        "    if (!ops.write (0, 1, marker) || !ops.sync ()) return Open::Failed;\n"
        "    if (!ops.write (1, static_cast<uint32_t> (bb), bitmap)) return Open::Failed;\n",
    )
    text = replace_once(
        text,
        "    if (header == 0) {\n"
        "      for (uint64_t b = 0; b < bb; ++b) if (!ops.read (1 + b, 1, bitmap + b * kBlock)) return Open::Failed;\n"
        "      // Bits past the last page must be clear, or the loader would read blocks outside the window.\n"
        "      for (uint64_t i = pages; i < bb * 8ULL * kBlock; ++i) if (has (i)) return Open::Failed;\n"
        "      for (uint64_t i = 0; i < pages; ++i) present += has (i);\n"
        "      active = true;\n"
        "      return Open::Resumed;\n"
        "    }\n",
        "    if (header == 0) {\n"
        "      constexpr uint64_t kBitmapBatch = 128;\n"
        "      for (uint64_t b = 0; b < bb;) {\n"
        "        uint32_t n = uint32_t (bb - b < kBitmapBatch ? bb - b : kBitmapBatch);\n"
        "        if (!ops.read (1 + b, n, bitmap + b * kBlock)) return Open::Failed;\n"
        "        b += n;\n"
        "      }\n"
        "      // Bits past the last page must be clear, or the loader would read blocks outside the window.\n"
        "      for (uint64_t i = pages; i < bb * 8ULL * kBlock; ++i) if (has (i)) return Open::Failed;\n"
        "      const uint64_t words = (bb * kBlock) / sizeof (uint64_t);\n"
        "      for (uint64_t w = 0; w < words; ++w) {\n"
        "        uint64_t v = 0;\n"
        "        memcpy (&v, bitmap + w * sizeof (uint64_t), sizeof (uint64_t));\n"
        "        present += uint64_t (__builtin_popcountll (v));\n"
        "      }\n"
        "      active = true;\n"
        "      return Open::Resumed;\n"
        "    }\n",
    )
    return text


def patch_ramblock_async(ram_txt, replace_once):
    """Wire disk1 (userdata) direct-mode reads and writes into native_ufs_store_async_rw -> IOStorage::complete."""
    ram_txt = replace_once(
        ram_txt,
        "int native_ufs_store_write_cached(uint64_t, uint32_t, const void *);\n",
        "int native_ufs_store_write_cached(uint64_t, uint32_t, const void *);\n"
        "typedef void (*native_ufs_async_cb_t)(void *ctx, int ok, uint32_t bytes, int quarantined);\n"
        "int native_ufs_store_async_rw(uint64_t, uint32_t, void *, int, int, native_ufs_async_cb_t, void *);\n"
        "extern \"C\" volatile uint32_t enuma_rb_async_enabled = 1u;\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "  struct PageRange { uint64_t first, last; bool used; } ranges[kRanges] = {};\n"
        "  uint32_t inflight = 0;   // direct requests running without the gate (gate held to change it)\n",
        "  struct PageRange { uint64_t first, last; bool used; bool isWrite; } ranges[kRanges] = {};\n"
        "  uint32_t asyncWritesInflight = 0;\n"
        "  bool flushDraining = false;\n"
        "  uint32_t inflight = 0;   // direct requests running without the gate (gate held to change it)\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "  void takeRange(uint64_t first, uint64_t last) {\n"
        "    IOLockLock(rangeLock);\n"
        "    for (;;) {\n"
        "      int slot = -1;\n"
        "      bool busy = false;\n"
        "      for (unsigned k = 0; k < kRanges; ++k) {\n"
        "        if (!ranges[k].used) { if (slot < 0) slot = static_cast<int>(k); continue; }\n"
        "        if (ranges[k].first <= last && first <= ranges[k].last) busy = true;\n"
        "      }\n"
        "      if (!busy && slot >= 0) { ranges[slot] = {first, last, true}; break; }\n"
        "      IOLockSleep(rangeLock, ranges, THREAD_UNINT);\n"
        "    }\n"
        "    IOLockUnlock(rangeLock);\n"
        "  }\n"
        "  void giveRange(uint64_t first, uint64_t last) {\n"
        "    IOLockLock(rangeLock);\n"
        "    for (unsigned k = 0; k < kRanges; ++k)\n"
        "      if (ranges[k].used && ranges[k].first == first && ranges[k].last == last) { ranges[k].used = false; break; }\n"
        "    IOLockWakeup(rangeLock, ranges, false);\n"
        "    IOLockUnlock(rangeLock);\n"
        "  }\n",
        "  static bool rangeConflicts(const PageRange &r, uint64_t first, uint64_t last, bool isWrite) {\n"
        "    return r.used && r.first <= last && first <= r.last && (isWrite || r.isWrite);\n"
        "  }\n"
        "  void takeRangeMode(uint64_t first, uint64_t last, bool isWrite) {\n"
        "    IOLockLock(rangeLock);\n"
        "    for (;;) {\n"
        "      int slot = -1;\n"
        "      bool busy = (isWrite && flushDraining);\n"
        "      for (unsigned k = 0; k < kRanges; ++k) {\n"
        "        if (!ranges[k].used) { if (slot < 0) slot = static_cast<int>(k); continue; }\n"
        "        if (rangeConflicts(ranges[k], first, last, isWrite)) busy = true;\n"
        "      }\n"
        "      if (!busy && slot >= 0) { ranges[slot] = {first, last, true, isWrite}; break; }\n"
        "      IOLockSleep(rangeLock, ranges, THREAD_UNINT);\n"
        "    }\n"
        "    IOLockUnlock(rangeLock);\n"
        "  }\n"
        "  void giveRangeMode(uint64_t first, uint64_t last, bool isWrite) {\n"
        "    IOLockLock(rangeLock);\n"
        "    for (unsigned k = 0; k < kRanges; ++k)\n"
        "      if (ranges[k].used && ranges[k].first == first && ranges[k].last == last && ranges[k].isWrite == isWrite) {\n"
        "        ranges[k].used = false; break;\n"
        "      }\n"
        "    IOLockWakeup(rangeLock, ranges, false);\n"
        "    IOLockUnlock(rangeLock);\n"
        "  }\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "    IORWLockWrite(flushRw);   // waits for the writes in progress; their bits are set when they release it\n",
        "    IORWLockWrite(flushRw);   // waits for the writes in progress; their bits are set when they release it\n"
        "    IOLockLock(rangeLock);\n"
        "    flushDraining = true;\n"
        "    while (asyncWritesInflight > 0u) IOLockSleep(rangeLock, &asyncWritesInflight, THREAD_UNINT);\n"
        "    IOLockUnlock(rangeLock);\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "    IORWLockUnlock(flushRw);\n",
        "    IOLockLock(rangeLock);\n"
        "    flushDraining = false;\n"
        "    IOLockWakeup(rangeLock, &flushDraining, false);\n"
        "    IOLockWakeup(rangeLock, ranges, false);\n"
        "    IOLockUnlock(rangeLock);\n"
        "    IORWLockUnlock(flushRw);\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "  IOReturn directReadWrite(IOMemoryDescriptor *buffer, uint64_t offset, uint64_t bytes, uint64_t *actual, uint64_t *waited);\n",
        "  struct RamAsyncReq {\n"
        "    NativeRamBlock *self;\n"
        "    IOMemoryDescriptor *buffer;\n"
        "    IOStorageCompletion completion;\n"
        "    uint8_t *stageBuf;\n"
        "    uint64_t firstPage;\n"
        "    uint64_t lastPage;\n"
        "    uint32_t nPages;\n"
        "    uint32_t skip;\n"
        "    uint64_t bytes;\n"
        "    uint64_t entered;\n"
        "    uint64_t waited;\n"
        "    bool isWrite;\n"
        "  };\n"
        "  bool tryTakeAsyncRange(uint64_t first, uint64_t last, bool isWrite) {\n"
        "    IOLockLock(rangeLock);\n"
        "    if (isWrite && flushDraining) { IOLockUnlock(rangeLock); return false; }\n"
        "    int slot = -1;\n"
        "    for (unsigned k = 0; k < kRanges; ++k) {\n"
        "      if (!ranges[k].used) { if (slot < 0) slot = static_cast<int>(k); continue; }\n"
        "      if (rangeConflicts(ranges[k], first, last, isWrite)) { IOLockUnlock(rangeLock); return false; }\n"
        "    }\n"
        "    if (slot < 0) { IOLockUnlock(rangeLock); return false; }\n"
        "    ranges[slot] = {first, last, true, isWrite};\n"
        "    if (isWrite) ++asyncWritesInflight;\n"
        "    IOLockUnlock(rangeLock);\n"
        "    return true;\n"
        "  }\n"
        "  void giveAsyncRange(uint64_t first, uint64_t last, bool isWrite) {\n"
        "    IOLockLock(rangeLock);\n"
        "    for (unsigned k = 0; k < kRanges; ++k)\n"
        "      if (ranges[k].used && ranges[k].first == first && ranges[k].last == last && ranges[k].isWrite == isWrite) {\n"
        "        ranges[k].used = false; break;\n"
        "      }\n"
        "    if (isWrite) {\n"
        "      if (asyncWritesInflight > 0u) --asyncWritesInflight;\n"
        "      if (asyncWritesInflight == 0u && flushDraining) IOLockWakeup(rangeLock, &asyncWritesInflight, false);\n"
        "    }\n"
        "    IOLockWakeup(rangeLock, ranges, false);\n"
        "    IOLockUnlock(rangeLock);\n"
        "  }\n"
        "  static void ramAsyncComplete(void *ctx, int ok, uint32_t xferBytes, int quarantined) {\n"
        "    RamAsyncReq *req = static_cast<RamAsyncReq *>(ctx);\n"
        "    if (!req) return;\n"
        "    NativeRamBlock *self = req->self;\n"
        "    IOMemoryDescriptor *buffer = req->buffer;\n"
        "    IOStorageCompletion comp = req->completion;\n"
        "    uint8_t *stageBuf = req->stageBuf;\n"
        "    const uint64_t firstPage = req->firstPage;\n"
        "    const uint64_t lastPage = req->lastPage;\n"
        "    const uint32_t nPages = req->nPages;\n"
        "    const uint32_t skip = req->skip;\n"
        "    const uint64_t bytes = req->bytes;\n"
        "    const uint64_t entered = req->entered;\n"
        "    const uint64_t waited = req->waited;\n"
        "    const bool isWrite = req->isWrite;\n"
        "    IOFree(req, sizeof(*req));\n"
        "    uint64_t done = 0;\n"
        "    IOReturn result = kIOReturnIOError;\n"
        "    if (isWrite) {\n"
        "      if (ok && xferBytes == nPages * 4096u) {\n"
        "        StoreOps store; store.cached = self->writeBack;\n"
        "        IOLockLock(self->bitLock);\n"
        "        const bool committed = self->overlay.commitRun(store, firstPage, nPages);\n"
        "        if (committed && self->writeBack) { self->unflushed = true; self->armFlush(); }\n"
        "        IOLockUnlock(self->bitLock);\n"
        "        if (committed) {\n"
        "          done = bytes;\n"
        "          result = kIOReturnSuccess;\n"
        "          __atomic_fetch_add(&native_data_persist_writes, nPages, __ATOMIC_RELAXED);\n"
        "          __atomic_fetch_add(&native_data_persist_syncs, 1, __ATOMIC_RELAXED);\n"
        "          native_data_persist_present = self->overlay.present;\n"
        "          enuma_ds_pages(self->overlay.present);\n"
        "        }\n"
        "      }\n"
        "      if (result != kIOReturnSuccess) {\n"
        "        enuma_ds_reason(DS_IO);\n"
        "        __atomic_store_n(&self->directFailed, true, __ATOMIC_RELEASE);\n"
        "        native_data_persist_state = 5;\n"
        "        __atomic_fetch_add(&native_data_persist_errors, 1, __ATOMIC_RELAXED);\n"
        "      }\n"
        "      self->giveAsyncRange(firstPage, lastPage, true);\n"
        "    } else {\n"
        "      if (ok && xferBytes == nPages * 4096u) {\n"
        "        __atomic_fetch_add(&native_data_persist_loaded, nPages, __ATOMIC_RELAXED);\n"
        "        const uint64_t copied = buffer->writeBytes(0, stageBuf + skip, bytes);\n"
        "        done = copied;\n"
        "        result = (copied == bytes) ? kIOReturnSuccess : kIOReturnIOError;\n"
        "        if (result == kIOReturnSuccess && !__atomic_load_n(&self->directFailed, __ATOMIC_ACQUIRE) &&\n"
        "            !__atomic_load_n(&native_data_persist_writes, __ATOMIC_RELAXED)) {\n"
        "          enuma_ds_set(1u << DS_READ, 1u << DS_READ);\n"
        "        }\n"
        "      } else {\n"
        "        enuma_ds_reason(DS_IO);\n"
        "        native_data_persist_state = 5;\n"
        "        __atomic_fetch_add(&native_data_persist_errors, 1, __ATOMIC_RELAXED);\n"
        "      }\n"
        "      buffer->complete(kIODirectionIn);\n"
        "      self->giveAsyncRange(firstPage, lastPage, false);\n"
        "    }\n"
        "    if (!quarantined) {\n"
        "      self->giveStage(stageBuf);\n"
        "    }\n"
        "    const uint64_t spent = mach_absolute_time() - entered;\n"
        "    __atomic_fetch_add(isWrite ? &native_data_io_writes : &native_data_io_reads, 1, __ATOMIC_RELAXED);\n"
        "    __atomic_fetch_add(isWrite ? &native_data_io_write_bytes : &native_data_io_read_bytes, bytes, __ATOMIC_RELAXED);\n"
        "    __atomic_fetch_add(isWrite ? &native_data_io_write_ticks : &native_data_io_read_ticks, spent, __ATOMIC_RELAXED);\n"
        "    __atomic_fetch_add(isWrite ? &native_ram_block_writes : &native_ram_block_reads, 1, __ATOMIC_RELAXED);\n"
        "    __atomic_fetch_add(&native_data_io_gate_ticks, waited, __ATOMIC_RELAXED);\n"
        "    for (uint64_t seen = __atomic_load_n(&native_data_io_max_ticks, __ATOMIC_RELAXED); spent > seen &&\n"
        "         !__atomic_compare_exchange_n(&native_data_io_max_ticks, &seen, spent, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED);) {}\n"
        "    if (result) __atomic_fetch_add(&native_ram_block_failures, 1, __ATOMIC_RELAXED);\n"
        "    IOLockLock(self->gate);\n"
        "    if (!--self->inflight && !self->online) IOLockWakeup(self->gate, &self->inflight, false);\n"
        "    IOLockUnlock(self->gate);\n"
        "    if (comp.action) comp.action(comp.target, comp.parameter, result, done);\n"
        "    if (buffer) buffer->release();\n"
        "    self->release();\n"
        "  }\n"
        "  bool tryDirectAsync(IOMemoryDescriptor *buffer, uint64_t offset, uint64_t bytes,\n"
        "                      uint64_t entered, uint64_t waited, IOStorageCompletion *completion) {\n"
        "    static volatile int s_rb_async_parsed = 0;\n"
        "    if (__builtin_expect(!__atomic_load_n(&s_rb_async_parsed, __ATOMIC_ACQUIRE), 0)) {\n"
        "      uint32_t rbAsync = 1u;\n"
        "      PE_parse_boot_argn(\"enuma-rb-async\", &rbAsync, sizeof(rbAsync));\n"
        "      __atomic_store_n(&enuma_rb_async_enabled, rbAsync ? 1u : 0u, __ATOMIC_RELEASE);\n"
        "      __atomic_store_n(&s_rb_async_parsed, 1, __ATOMIC_RELEASE);\n"
        "    }\n"
        "    if (!__atomic_load_n(&enuma_rb_async_enabled, __ATOMIC_ACQUIRE)) return false;\n"
        "    if (!overlay.active) return false;\n"
        "    const bool isWrite = (buffer->getDirection() == kIODirectionOut);\n"
        "    if (isWrite && (overlay.readOnly || __atomic_load_n(&directFailed, __ATOMIC_ACQUIRE))) return false;\n"
        "    const uint64_t first = offset / 4096u;\n"
        "    const uint64_t last = (offset + bytes - 1u) / 4096u;\n"
        "    const uint32_t skip = static_cast<uint32_t>(offset & 4095u);\n"
        "    const uint64_t nPages64 = last - first + 1u;\n"
        "    if (nPages64 == 0u || nPages64 > kStagePages) return false;\n"
        "    const uint32_t nPages = static_cast<uint32_t>(nPages64);\n"
        "    if (isWrite) {\n"
        "      if (skip != 0u || (bytes & 4095u) != 0u) return false;\n"
        "      if (!writeBack) {\n"
        "        bool allHas = true;\n"
        "        IOLockLock(bitLock);\n"
        "        for (uint64_t p = first; p <= last; ++p) if (!overlay.has(p)) { allHas = false; break; }\n"
        "        IOLockUnlock(bitLock);\n"
        "        if (!allHas) return false;\n"
        "      }\n"
        "    } else {\n"
        "      bool allHas = true;\n"
        "      IOLockLock(bitLock);\n"
        "      for (uint64_t p = first; p <= last; ++p) if (!overlay.has(p)) { allHas = false; break; }\n"
        "      IOLockUnlock(bitLock);\n"
        "      if (!allHas) return false;\n"
        "    }\n"
        "    uint8_t *stageBuf = tryTakeStage();\n"
        "    if (!stageBuf) return false;\n"
        "    if (!tryTakeAsyncRange(first, last, isWrite)) { giveStage(stageBuf); return false; }\n"
        "    if (isWrite) {\n"
        "      if (buffer->readBytes(0, stageBuf, bytes) != bytes) {\n"
        "        giveAsyncRange(first, last, true);\n"
        "        giveStage(stageBuf);\n"
        "        return false;\n"
        "      }\n"
        "    } else {\n"
        "      if (buffer->prepare(kIODirectionIn) != kIOReturnSuccess) {\n"
        "        giveAsyncRange(first, last, false);\n"
        "        giveStage(stageBuf);\n"
        "        return false;\n"
        "      }\n"
        "    }\n"
        "    RamAsyncReq *req = static_cast<RamAsyncReq *>(IOMalloc(sizeof(*req)));\n"
        "    if (!req) {\n"
        "      if (!isWrite) buffer->complete(kIODirectionIn);\n"
        "      giveAsyncRange(first, last, isWrite);\n"
        "      giveStage(stageBuf);\n"
        "      return false;\n"
        "    }\n"
        "    this->retain();\n"
        "    if (!isWrite) buffer->retain();\n"
        "    req->self = this;\n"
        "    req->buffer = isWrite ? nullptr : buffer;\n"
        "    req->completion = *completion;\n"
        "    req->stageBuf = stageBuf;\n"
        "    req->firstPage = first;\n"
        "    req->lastPage = last;\n"
        "    req->nPages = nPages;\n"
        "    req->skip = skip;\n"
        "    req->bytes = bytes;\n"
        "    req->entered = entered;\n"
        "    req->waited = waited;\n"
        "    req->isWrite = isWrite;\n"
        "    const int submitted = native_ufs_store_async_rw(\n"
        "        persist::pageBlock(overlay.pages, first), nPages, stageBuf,\n"
        "        isWrite ? 1 : 0, (isWrite && !writeBack) ? 1 : 0, ramAsyncComplete, req);\n"
        "    if (submitted) return true;\n"
        "    if (!isWrite) { buffer->complete(kIODirectionIn); buffer->release(); }\n"
        "    this->release();\n"
        "    IOFree(req, sizeof(*req));\n"
        "    giveAsyncRange(first, last, isWrite);\n"
        "    giveStage(stageBuf);\n"
        "    return false;\n"
        "  }\n"
        "  IOReturn directReadWrite(IOMemoryDescriptor *buffer, uint64_t offset, uint64_t bytes, uint64_t *actual, uint64_t *waited);\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "  if (write) { takeRange(first, last); IORWLockRead(flushRw); }\n",
        "  takeRangeMode(first, last, write);\n"
        "  if (write) { IORWLockRead(flushRw); }\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "  if (write) { IORWLockUnlock(flushRw); giveRange(first, last); }\n",
        "  if (write) { IORWLockUnlock(flushRw); }\n"
        "  giveRangeMode(first, last, write);\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "  if (direct) {\n"
        "    ++inflight;\n"
        "    IOLockUnlock(gate);\n"
        "    uint64_t done = 0, waited = gated - entered;\n",
        "  if (direct) {\n"
        "    ++inflight;\n"
        "    IOLockUnlock(gate);\n"
        "    if (tryDirectAsync(buffer, block * 512, bytes, entered, gated - entered, completion)) {\n"
        "      return kIOReturnSuccess;\n"
        "    }\n"
        "    uint64_t done = 0, waited = gated - entered;\n",
    )
    ram_txt = replace_once(
        ram_txt,
        "    completion->action(completion->target, completion->parameter, result, done);\n",
        "    if (completion && completion->action) completion->action(completion->target, completion->parameter, result, done);\n",
    )
    return ram_txt


def build(headers, output):
    core = load_core()
    output.mkdir()
    base = output / "base"
    bindings = output / "bindings"
    core.ramblock(headers, base, expect_sha256=None)
    core.bindings(headers, base / "NativeRamBlock.o", bindings,
                  expect_native_sha256=None,
                  expect_archive_sha256=None)
    candidate = runpy.run_path(str(STORE / "build.py"))
    live = runpy.run_path(str(STORE / "live.py"))
    source = base / "source/NativeRamBlock.cpp"
    ram_txt = live["stage_ram"](source.read_text(), candidate["replace_once"])
    ram_txt = candidate["replace_once"](
        ram_txt,
        "  static constexpr uint32_t kStagePool = 16, kRanges = 32;",
        "  static constexpr uint32_t kStagePool = 24, kRanges = 32;",
    )
    ram_txt = candidate["replace_once"](
        ram_txt,
        "  static constexpr unsigned kReadExtra = 3;",
        "  static constexpr unsigned kReadExtra = 15;",
    )
    ram_txt = patch_ramblock_async(ram_txt, candidate["replace_once"])
    source.write_text(ram_txt)
    direct_hdr = base / "source/DirectDisk.h"
    direct_hdr.write_text(candidate["replace_once"](
        direct_hdr.read_text(),
        "static constexpr unsigned kDirectMaxExtra = 7;",
        "static constexpr unsigned kDirectMaxExtra = 15;",
    ))
    overlay_hdr = base / "source/PersistOverlay.h"
    overlay_hdr.write_text(patch_persist_overlay(overlay_hdr.read_text(), candidate["replace_once"]))
    lines = (base / "command.txt").read_text().splitlines()
    directory = shlex.split(lines[0])
    if len(lines) != 2 or len(directory) != 2 or directory[0] != "cd":
        raise ValueError("invalid generated compile command")
    obj = output / "NativeRamBlock.o"
    command = shlex.split(lines[1])
    command[command.index("-o") + 1] = str(obj)
    command[command.index("-MF") + 1] = str(obj.with_suffix(".d"))
    command.extend(("-DXNU_ENUMA_DATA_STORE=1", "-I", str(STORE)))
    env = dict(os.environ)
    for name in ("CCC_OVERRIDE_OPTIONS", "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH",
                 "OBJC_INCLUDE_PATH", "SDKROOT", "IPHONEOS_DEPLOYMENT_TARGET",
                 "MACOSX_DEPLOYMENT_TARGET"):
        env.pop(name, None)
    env["LC_ALL"] = "C"
    core.run(command, cwd=directory[1], env=env)
    shutil.copyfile(bindings / "original-bindings.o", output / "original-bindings.o")
    archive = output / "libRamBlock.a"
    shutil.copyfile(bindings / archive.name, archive)
    core.run([core.AR, "rD", archive, obj], env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    build(args.headers.resolve(), args.output.resolve())


if __name__ == "__main__":
    main()
