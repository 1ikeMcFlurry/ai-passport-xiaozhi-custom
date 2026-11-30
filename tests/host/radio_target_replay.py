"""Run the shipping ESP32-C3 radio player, including its MP3 decoder, on captured streams.

Requires unicorn 2.1 and pyelftools. The ELF supplies all executable code. Only
HTTP, audio HAL, RTOS scheduling, system heap and ROM operations are substituted.
The two target tasks share memory and switch at the real blocking boundaries.
"""
import argparse
from pathlib import Path
import struct
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_RISCV, UC_MODE_RISCV32, UC_HOOK_CODE, UC_HOOK_MEM_INVALID, UC_HOOK_MEM_WRITE
from unicorn.riscv_const import (UC_RISCV_REG_A0, UC_RISCV_REG_PC, UC_RISCV_REG_RA,
                                 UC_RISCV_REG_SP, UC_RISCV_REG_GP)

def replay(elf, sample, cancel_after=0, fail_allocation=0, fail_http=False, fail_task=False,
           public_http=False, fail_stream=False, fragmented_heap=False, weather=None, rom=None, volume=100):
    cpu = Uc(UC_ARCH_RISCV, UC_MODE_RISCV32)
    symbols = {s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
    pages = set()
    def map_region(start, size):
        for page in range(start & ~4095, (start+size+4095) & ~4095, 4096):
            if page not in pages:
                cpu.mem_map(page, 4096)
                pages.add(page)
    for segment in elf.iter_segments():
        if segment["p_type"] == "PT_LOAD":
            start = segment["p_vaddr"]
            map_region(start, segment["p_memsz"])
            cpu.mem_write(start, segment.data())
    map_region(0x40000000, 0x10000)
    if rom is not None:
        for segment in rom.iter_segments():
            start = segment["p_vaddr"]
            if segment["p_type"] == "PT_LOAD" and 0x3ff00000 <= start < 0x40100000:
                map_region(start,segment["p_memsz"])
                cpu.mem_write(start,segment.data())
    base = 0x20000000
    map_region(base, 0x100000)
    def word(at, *values):
        cpu.mem_write(at, struct.pack("<"+"I"*len(values), *values))
    def reg(i):
        return cpu.reg_read(UC_RISCV_REG_A0+i)
    def set_arg(i, value):
        cpu.reg_write(UC_RISCV_REG_A0+i, value)
    def finish(value=0):
        set_arg(0, value)
        cpu.reg_write(UC_RISCV_REG_PC, cpu.reg_read(UC_RISCV_REG_RA))
    def hook(at, func):
        cpu.hook_add(UC_HOOK_CODE, lambda *_: func(), begin=at, end=at)
    def system(name, func):
        if name in symbols:
            if 0x40000000 <= symbols[name] < 0x40010000:
                word(symbols[name], 0x00008067)
            hook(symbols[name], func)

    contexts, running, pending = {}, "network", None
    audio_suspended = False
    task_created = task_deleted = 0
    task_stack = 0
    create_calls = 0
    stack_low = {"network": base+0xff000, "audio": base+0x20000}
    switches = 0
    def switch():
        nonlocal pending, switches
        other = "audio" if running == "network" else "network"
        if other not in contexts or (other == "audio" and audio_suspended): return
        contexts[running] = cpu.context_save()
        pending = other
        cpu.emu_stop()  # Restore outside the instruction callback / translated block.
        switches += 1
        assert switches < 20000, "task deadlock"
    def create_task():
        nonlocal task_created, task_stack, audio_suspended, create_calls
        assert task_created == task_deleted
        create_calls += 1
        if fail_task: finish(0); return
        entry, task_stack, argument, handle = reg(0), reg(2), reg(3), reg(5)
        assert task_stack == 6144 and reg(4)==7
        word(handle, 0x2222)
        finish(1)
        parent = cpu.context_save()
        cpu.reg_write(UC_RISCV_REG_PC, entry)
        cpu.reg_write(UC_RISCV_REG_SP, base+0x20000)
        cpu.reg_write(UC_RISCV_REG_RA, base+0x12c)
        set_arg(0, argument)
        contexts["audio"] = cpu.context_save()
        cpu.context_restore(parent)
        task_created += 1
        audio_suspended = False
        switch()  # Higher-priority audio task waits for its first network data.
    def delay():
        finish(); switch()
    def suspend():
        nonlocal audio_suspended
        assert running == "audio" and not reg(0)
        audio_suspended = True
        switch()
    def delete_task():
        nonlocal task_deleted
        assert running == "network" and audio_suspended and reg(0)==0x2222
        task_deleted += 1; finish()
    def stack_write(uc, access, address, size, value, arg):
        if base+0x10000 <= address < base+0x20000:
            stack_low["audio"] = min(stack_low["audio"], address)
            assert address >= base+0x20000-task_stack, "audio stack overflow"
        elif base+0xf0000 <= address < base+0xff000:
            stack_low["network"] = min(stack_low["network"], address)
            if weather:
                assert address >= base+0xff000-27*1024, "voice worker stack overflow"
    cpu.hook_add(UC_HOOK_MEM_WRITE,stack_write,begin=base+0x10000,end=base+0x1ffff)
    cpu.hook_add(UC_HOOK_MEM_WRITE,stack_write,begin=base+0xf0000,end=base+0xfefff)
    system("xTaskCreate",create_task)
    system("xTaskCreatePinnedToCore",create_task)
    system("vTaskDelay",delay)
    system("vTaskSuspend",suspend)
    system("vTaskDelete",delete_task)
    def stack_free():
        top = base + (0x20000 if running == "audio" else 0xff000)
        size = task_stack if running == "audio" else 27 * 1024
        return size - (top - min(stack_low[running], cpu.reg_read(UC_RISCV_REG_SP)))
    system("uxTaskGetStackHighWaterMark",lambda:finish(stack_free()))
    if fragmented_heap:
        system("xTaskGetCurrentTaskHandle", lambda: finish(1 if running == "network" else 2))
        system("vPortEnterCritical", finish)
        system("vPortExitCritical", finish)
        system("codec_metric", finish)
    else:
        system("xz_codec_memory_radio_enter",lambda:finish(1))
        system("xz_codec_memory_radio_leave",finish)

    live = {}
    allocation_sites = {}
    libc_sites = []
    if weather:
        table = elf.get_section_by_name(".symtab")
        for name in ("_Balloc", "_dtoa_r"):
            sym = table.get_symbol_by_name(name)[0]
            libc_sites.append(range(sym["st_value"],sym["st_value"]+sym["st_size"]))
    def app_allocations():
        # Only these exact libc allocation sites hold task-lifetime numeric
        # caches. Check their size each turn, and all heap blocks at task exit.
        return sorted(n for ptr,n in live.items()
                      if not any(allocation_sites[ptr] in site for site in libc_sites))
    peak = 0
    streaming = False
    allocations = 0
    cold_start = False
    def allocate(size):
        nonlocal peak, allocations
        allocations += 1
        block_limit = 2000 if cold_start else 5000
        if allocations == fail_allocation or (fragmented_heap and size > block_limit):
            finish(0)
            return 0
        ptr = base+0x30000
        for addr, length in sorted(live.items()):
            if ptr + size <= addr: break
            ptr = addr + ((length+15) & ~15)
        assert ptr+size <= base+0xe0000
        live[ptr] = size
        allocation_sites[ptr] = cpu.reg_read(UC_RISCV_REG_RA)
        peak = max(peak, sum(live.values()))
        finish(ptr)
        return ptr
    def release(ptr):
        if ptr:
            del live[ptr]
            del allocation_sites[ptr]
        finish()
    def copy():
        cpu.mem_write(reg(0),bytes(cpu.mem_read(reg(1),reg(2))))
        finish(reg(0))
    system("malloc",lambda:allocate(reg(0)))
    def zeroed(size):
        ptr = allocate(size)
        if ptr: cpu.mem_write(ptr, bytes(size))
    def resize():
        old, size = reg(0), reg(1)
        ptr = allocate(size)
        if ptr and old:
            cpu.mem_write(ptr,bytes(cpu.mem_read(old,min(live[old],size))))
            del live[old]
            del allocation_sites[old]
    system("calloc",lambda:zeroed(reg(0)*reg(1)))
    system("realloc",resize)
    system("free",lambda:release(reg(0)))
    if fragmented_heap:
        system("heap_caps_malloc",lambda:allocate(reg(0)))
        system("heap_caps_free",lambda:release(reg(0)))
    else:
        system("media_lib_module_malloc",lambda:allocate(reg(1)))
        system("media_lib_module_calloc",lambda:zeroed(reg(1)*reg(2)))
        system("media_lib_free",lambda:release(reg(0)))
    system("memcpy",copy)
    system("memmove",copy)
    system("memset",lambda:(cpu.mem_write(reg(0),bytes([reg(1)&255])*reg(2)),finish(reg(0))))
    def cstring(at, limit=65536):
        value = bytearray()
        for i in range(limit):
            b = cpu.mem_read(at+i,1)[0]
            if not b: break
            value.append(b)
        return bytes(value)
    system("strlen",lambda:finish(len(cstring(reg(0)))))
    system("strncmp",lambda:finish(0 if cstring(reg(0),reg(2))==cstring(reg(1),reg(2)) else 1))
    system("strcmp",lambda:finish(0 if cstring(reg(0))==cstring(reg(1)) else 1))
    system("esp_log_write",finish)
    system("esp_log_timestamp",lambda:finish(0))
    system("esp_log_early_timestamp",lambda:finish(0))
    system("esp_log",finish)
    system("esp_timer_get_time",lambda:(set_arg(1,0),finish(0)))
    def divide64(with_remainder=False):
        value = reg(0) | (reg(1)<<32)
        divisor = reg(2) | (reg(3)<<32)
        quotient, remainder = divmod(value,divisor)
        if with_remainder and reg(4): cpu.mem_write(reg(4),struct.pack("<Q",remainder))
        set_arg(1,quotient>>32);finish(quotient&0xffffffff)
    system("__udivdi3",divide64)
    system("__udivmoddi4",lambda:divide64(True))
    system("__clzsi2",lambda:finish(32-reg(0).bit_length()))
    system("esp_rom_printf",finish)
    system("printf",finish)
    # The decoder selects its C3 implementation from the hardware revision.
    system("efuse_hal_get_major_chip_version",lambda:finish(0))
    system("efuse_hal_get_minor_chip_version",lambda:finish(4))

    code = base+0x100
    config, audio, ops, station, data = [base+n for n in (0x1000,0x1100,0x1200,0x1300,0x4000)]
    chunks = memoryview(sample)
    payload_address = data
    weather_visits = {"geo": 0, "forecast": 0}
    feed, ctx, resume, offset = 0,0,0,0
    frames, amplitude, rate, acquired, released = 0,0,0,0,0
    sizes = (1,7,511,1024,373)
    turn = 0
    def send_chunk():
        nonlocal turn, offset
        if offset == len(chunks) or (cancel_after and frames>=cancel_after):
            cpu.reg_write(UC_RISCV_REG_RA,resume)
            finish(int(offset == len(chunks) and not cancel_after and not fail_stream))
            return
        length = min(sizes[turn%len(sizes)], len(chunks)-offset)
        set_arg(0,payload_address+offset); set_arg(1,length); set_arg(2,ctx)
        offset += length; turn += 1
        cpu.reg_write(UC_RISCV_REG_RA,code)
        cpu.reg_write(UC_RISCV_REG_PC,feed)
    def visit():
        nonlocal feed, ctx, resume, streaming, offset, turn, chunks, payload_address
        url = cstring(reg(0)) if weather else b""
        if weather and (b"/v1/search?" in url or b"/v1/forecast?" in url):
            key = "geo" if b"/v1/search?" in url else "forecast"
            weather_visits[key] += 1
            chunks = memoryview(weather[key])
            payload_address = base+0x28000
            cpu.mem_write(payload_address,bytes(chunks))
        else:
            assert app_allocations() == [], "decoder still live at connect"
            chunks = memoryview(sample)
            payload_address = data
            streaming = True
        if fail_http:
            finish(0)
            return
        feed, ctx, resume, offset, turn = reg(1), reg(2), cpu.reg_read(UC_RISCV_REG_RA), 0, 0
        send_chunk()
    def after_read():
        if reg(0):
            send_chunk()
        else:
            cpu.reg_write(UC_RISCV_REG_RA,resume); finish(int(not (cancel_after and frames>=cancel_after)))
    def acquire():
        nonlocal acquired
        assert streaming, "preparation must not open the speaker"
        acquired+=1; finish(1)
    def close_audio():
        nonlocal released
        released+=1; finish()
    def clock():
        nonlocal rate
        rate=reg(1); assert reg(2)==16 and reg(3)==1
        finish()
    def write():
        nonlocal frames, amplitude
        n=reg(2); assert n==240, "every speaker write must be one complete 120-frame DMA block"
        pcm=struct.unpack("<"+"h"*(n//2),cpu.mem_read(reg(1),n))
        amplitude=max(amplitude,*map(abs,pcm))
        frames+=1; word(reg(3),n); finish()
    system("xz_online_cancelled",lambda:finish(int(bool(cancel_after and frames>=cancel_after))))
    system("xz_http_visit",visit)
    hook(code,after_read)
    hook(code+4,acquire);hook(code+8,close_audio);hook(code+12,clock)
    hook(code+16,write);hook(code+20,finish)
    hook(code+28,lambda:finish(volume))
    # Legal target instructions let Unicorn translate the boundary trampolines.
    for addr in range(code,code+32,4): word(addr,0x00008067)
    word(config,audio,code+4,code+8)
    word(config+5*4,code+28)  # xz_config_t.get_volume
    word(audio,ops,0)
    word(ops,code+16,0,0,code+12,code+20,0,code+20,0,0)
    cpu.mem_write(data,sample)
    cpu.mem_write(station+80,b"http://example.org/stream.mp3\0" if public_http else b"https://example.org/stream.mp3\0")
    cpu.reg_write(UC_RISCV_REG_GP,symbols.get("__global_pointer$",0))
    cpu.reg_write(UC_RISCV_REG_SP,base+0xff000)
    last_access = None
    def call(name, *args):
        cpu.reg_write(UC_RISCV_REG_RA,code+24)
        for i, value in enumerate(args): set_arg(i,value)
        try:
            cpu.emu_start(symbols[name],code+24,count=20_000_000)
        except Exception as error:
            pc = cpu.reg_read(UC_RISCV_REG_PC)
            lr = cpu.reg_read(UC_RISCV_REG_RA)
            raise RuntimeError(f"{name}: PC={pc:#x}, return={lr:#x}, invalid access={last_access}") from error
        assert cpu.reg_read(UC_RISCV_REG_PC) == code+24, name
        return reg(0)

    def open_and_close_opus():
        handle = base+0x2000
        for name, args, close in (("encoder_open", (handle,), "esp_opus_enc_close"),
                                  ("decoder_open", (24000,handle), "esp_opus_dec_close")):
            word(handle,0)
            assert call(name,*args), name
            pointer, = struct.unpack("<I",cpu.mem_read(handle,4))
            assert pointer
            call(close,pointer)
        assert app_allocations() == []

    def bad_access(uc, access, address, size, value, arg):
        nonlocal last_access
        last_access = (hex(address),size)
        return False
    cpu.hook_add(UC_HOOK_MEM_INVALID,bad_access)
    probe_hits = [0, 0]
    worker_stack = 0
    libc_bytes = 0
    if weather:
        assert fragmented_heap and public_http
        # Supply the task-local newlib state normally set up by FreeRTOS. Its
        # decimal conversion caches are reclaimed when the task is deleted.
        reent = base+0x27000
        impure = symbols["_impure_ptr"]
        initial_reent = bytes(cpu.mem_read(impure,4))
        system("__getreent",lambda:finish(reent))
        word(impure,reent)
        saved_city = bytes(136)
        def load_city():
            cpu.mem_write(reg(0),saved_city)
            finish(int(bool(saved_city[0])))
        def save_city():
            nonlocal saved_city
            saved_city = bytes(cpu.mem_read(reg(0),136))
            finish(1)
        def at_wifi():
            nonlocal worker_stack
            worker_stack = cpu.reg_read(UC_RISCV_REG_SP)
            cpu.reg_write(UC_RISCV_REG_PC,code+24)
        def counted(index):
            probe_hits[index] += 1
        system("xz_home_load",load_city)
        system("xz_home_save",save_city)
        system("xz_online_seconds",lambda:(set_arg(1,0),finish(1+3601*weather_visits["forecast"])))
        system("xz_theme_boot",finish)
        system("codec_arena_metric",finish)
        system("xz_wifi_open",at_wifi)
        hook(symbols["esp_opus_enc_process"],lambda:counted(0))
        hook(symbols["esp_opus_dec_decode"],lambda:counted(1))
    failed = bool(fail_allocation or fail_http or fail_task or fail_stream)
    rounds = 24 if weather else 12 if fragmented_heap else 1
    for turn_index in range(rounds):
        if fragmented_heap:
            if weather:
                # Run the shipping worker through real encode and both decode rates.
                # Wi-Fi is the first external boundary following the cold self-test.
                cold_start = True
                cpu.reg_write(UC_RISCV_REG_SP,base+0xff000)
                # FreeRTOS schedules run() after start_worker has queued WORK_VOICE.
                word(symbols["pending_mode"], 2)
                call("run",0)
                assert worker_stack and probe_hits == [turn_index+1,2*(turn_index+1)]
                assert app_allocations() == [] and stack_free() >= 2048
                cold_start = False
                addr = base+0x26000
                cpu.mem_write(addr,'{"city":"深圳市"}'.encode()+b'\0')
                args = call("cJSON_Parse",addr)
                assert args and call("xz_weather_query",args,addr+256,384)
                assert "℃".encode() in cstring(addr+256)
                call("cJSON_Delete",args)
                assert weather_visits == {"geo":turn_index+1,"forecast":turn_index+1}
                cache_bytes = sum(live.values()) - sum(app_allocations())
                if turn_index == 0: libc_bytes = cache_bytes
                assert cache_bytes == libc_bytes and app_allocations() == []
            else:
                assert call("xz_codec_memory_begin")
            open_and_close_opus()
            assert call("xz_codec_memory_network_only") and call("xz_codec_memory_loan_begin")
        cpu.reg_write(UC_RISCV_REG_RA,code+24)
        set_arg(0,config);set_arg(1,station)
        previous_frames = frames
        try:
            cpu.reg_write(UC_RISCV_REG_PC,symbols["xz_radio_stream"])
            while pending or cpu.reg_read(UC_RISCV_REG_PC)!=code+24:
                if pending:
                    running, pending = pending, None
                    cpu.context_restore(contexts[running])
                cpu.emu_start(cpu.reg_read(UC_RISCV_REG_PC),code+24,count=150_000_000)
        except Exception as exc:
            pc=cpu.reg_read(UC_RISCV_REG_PC)
            near=max(((v,k) for k,v in symbols.items() if v<=pc),default=(0,""))
            raise RuntimeError(f"PC {pc:#x} near {near} frames={frames}, heap={live}") from exc
        assert bool(reg(0)) != bool(cancel_after or failed)
        if fragmented_heap:
            assert frames > previous_frames and acquired == released and task_created == task_deleted
            assert call("xz_codec_memory_loan_end") and call("xz_codec_memory_park")
            assert call("xz_codec_memory_idle_loan_begin")
            notice_tls = call("__wrap_esp_mbedtls_mem_calloc", 1, 17058)
            assert notice_tls and not call("xz_codec_memory_begin")
            cpu.mem_write(notice_tls, b"\xa5" * 17058)
            call("__wrap_esp_mbedtls_mem_free", notice_tls)
            assert call("xz_codec_memory_loan_end")
            assert cpu.mem_read(notice_tls, 17058) == bytes(17058)
            assert app_allocations() == []
    if fragmented_heap:
        assert call("xz_codec_memory_begin")
        open_and_close_opus()
        assert call("xz_codec_memory_end")
        if weather:
            call("xz_weather_release_task_cache")
            call("xz_weather_release_task_cache")  # An already empty chain is harmless.
            cpu.mem_write(impure,initial_reent)
            call("_reclaim_reent",reent)
    assert acquired==released==rounds*(3 if fail_stream else int(not failed)) and not live, (acquired,released,live)
    assert task_created==task_deleted==rounds*(0 if fail_task else 3 if (fail_stream or fail_http) else 1)
    if failed and not fail_stream:
        assert frames==0 and (not fail_allocation or allocations>=fail_allocation)
    elif cancel_after:
        # A live MP3 bit reservoir can legitimately yield silence in the first frames.
        assert frames==cancel_after, (frames,cancel_after)
    else:
        assert frames>=3 and amplitude>0, (frames,amplitude)
    return {"rounds":rounds,"dma_blocks":frames,"rate":rate,"peak_pcm":amplitude,"decoder_heap_peak":peak,
            "weather_requests":sum(weather_visits.values()),"voice_encode_decode":probe_hits,
            "libc_cache_bytes_before_task_exit":libc_bytes,
            "blocks_after_exit":len(live),
            "audio_stack_used":base+0x20000-stack_low["audio"],
            "network_stack_used_without_tls":base+0xff000-stack_low["network"],"task_switches":switches}

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("elf",type=Path)
    p.add_argument("samples",nargs="+",type=Path)
    p.add_argument("--weather-fixtures",type=Path,
                   help="Also replay voice, uncached weather and radio in one MCU instance with geo.json and forecast.json")
    p.add_argument("--soc-rom",type=Path,help="Matching Espressif C3 ROM ELF for the mixed replay")
    args=p.parse_args()
    if args.weather_fixtures and not args.soc_rom:
        p.error("--weather-fixtures requires --soc-rom for the codec math and C library")
    with args.elf.open("rb") as image:
        firmware=ELFFile(image)
        for path in args.samples:
            print(path.stem, replay(firmware,path.read_bytes()),flush=True)
        print("8 KiB HTTP queue wrap",replay(firmware,args.samples[0].read_bytes()*6,public_http=True),flush=True)
        print("real Opus - MP3 - Opus under a 5,000-byte heap-block limit",
              replay(firmware,args.samples[0].read_bytes(),public_http=True,fragmented_heap=True),flush=True)
        if args.weather_fixtures:
            weather = {name:(args.weather_fixtures/(name+".json")).read_bytes() for name in ("geo","forecast")}
            with args.soc_rom.open("rb") as rom:
                print("Mixed voice, weather and radio",replay(firmware,args.samples[0].read_bytes(),
                      public_http=True,fragmented_heap=True,weather=weather,rom=ELFFile(rom)),flush=True)
        print("midstream loss, bounded reconnect",replay(firmware,args.samples[0].read_bytes(),fail_stream=True),flush=True)
        print("stop after 3 DMA blocks",replay(firmware,args.samples[0].read_bytes(),cancel_after=3),flush=True)
        print("HTTP failure",replay(firmware,args.samples[0].read_bytes(),fail_http=True),flush=True)
        print("task allocation failure",replay(firmware,args.samples[0].read_bytes(),fail_task=True),flush=True)
        for failure in range(1,10):
            print("allocation failure",failure,replay(firmware,args.samples[0].read_bytes(),fail_allocation=failure),flush=True)

