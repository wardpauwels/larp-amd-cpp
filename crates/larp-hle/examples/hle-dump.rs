use larp_hle::modules::audio;
use larp_hle::runtime::Title;
use std::io::{self, Write};
use std::os::windows::ffi::OsStrExt;
use std::path::Path;

fn dump_async(out: &mut impl Write) -> io::Result<()> {
    use larp_hle::modules::xasync::*;
    use std::{ffi::c_void, ptr::null_mut, sync::Barrier};
    extern "system" fn completed(block: *mut AsyncBlock) {
        // SAFETY: the manual completion port runs this on the owning thread.
        unsafe { *(*block).context.cast::<u32>() += 1 };
    }

    let mut queue = std::ptr::null();
    assert_eq!(XTaskQueueCreate(0, 0, &mut queue), 0);
    let mut callbacks = 0u32;
    let mut block = AsyncBlock {
        queue,
        context: (&raw mut callbacks).cast(),
        callback: Some(completed),
        internal: [0; 4],
    };
    let expected = 0x1234_5678u32;
    let identity = (&raw const expected).cast::<c_void>();
    let block = &raw mut block;
    assert_eq!(finished_with(block, identity, Ok(bytes(expected))), 0);
    assert!(XTaskQueueDispatch(queue, 1, 0));
    assert_eq!(callbacks, 1);
    assert!(!XTaskQueueDispatch(queue, 1, 0));
    assert_eq!(
        XAsyncGetResult(block, identity, 0, null_mut(), null_mut()),
        E_NOT_SUFFICIENT_BUFFER
    );

    let block_address = block as usize;
    let identity_address = identity as usize;
    let ready = Barrier::new(2);
    let get = || {
        let mut value = 0u32;
        ready.wait();
        let status = result(
            block_address as *mut AsyncBlock,
            identity_address as *const c_void,
            &mut value,
        );
        (status, value)
    };
    let mut results = std::thread::scope(|scope| {
        let first = scope.spawn(get);
        [get(), first.join().unwrap()]
    });
    results.sort_unstable_by_key(|&(status, _)| status != 0);
    assert_eq!(results[0], (0, expected));
    assert_eq!(results[1].0, E_ILLEGAL_METHOD_CALL);

    let (release_old, old_gate) = std::sync::mpsc::channel::<()>();
    let (finished, old_finished) = std::sync::mpsc::channel::<()>();
    let (release_new, new_gate) = std::sync::mpsc::channel::<()>();
    // SAFETY: this thread owns the block and the previous call is finished.
    unsafe { (*block).callback = None };
    assert_eq!(
        pending_with(block, identity, move || {
            old_gate.recv().unwrap();
            finished.send(()).unwrap();
            Ok(bytes(0u32))
        }),
        0
    );
    XAsyncCancel(block);
    assert_eq!(XAsyncGetStatus(block, false), 0x8000_4004u32 as i32);
    let new_identity = (&raw const results).cast::<c_void>();
    assert_eq!(
        pending_with(block, new_identity, move || {
            new_gate.recv().unwrap();
            Ok(bytes(expected))
        }),
        0
    );
    release_old.send(()).unwrap();
    old_finished
        .recv_timeout(std::time::Duration::from_secs(2))
        .unwrap();
    // Match the reference unit test's check while the replacement is still blocked.
    std::thread::sleep(std::time::Duration::from_millis(20));
    assert_eq!(XAsyncGetStatus(block, false), 0x8000_000au32 as i32);
    release_new.send(()).unwrap();
    assert_eq!(XAsyncGetStatus(block, true), 0);
    let mut reused = 0u32;
    assert_eq!(result(block, new_identity, &mut reused), 0);
    assert_eq!(reused, expected);

    extern "system" fn on_work(raw: *mut c_void, canceled: bool) {
        // SAFETY: exactly one callback takes ownership of the boxed sender.
        let sender = unsafe { Box::from_raw(raw.cast::<std::sync::mpsc::Sender<bool>>()) };
        let _ = sender.send(canceled);
    }
    let (sender, canceled) = std::sync::mpsc::channel::<bool>();
    let context = Box::into_raw(Box::new(sender));
    let submitted = XTaskQueueSubmitDelayedCallback(queue, 0, 25, context.cast(), Some(on_work));
    if submitted != 0 {
        // SAFETY: a failed submission leaves the box with the caller.
        drop(unsafe { Box::from_raw(context) });
    }
    assert_eq!(submitted, 0);
    assert_eq!(XTaskQueueTerminate(queue, true, null_mut(), None), 0);
    assert!(
        canceled
            .recv_timeout(std::time::Duration::from_secs(2))
            .unwrap()
    );
    assert!(!XTaskQueueDispatch(queue, 0, 0));
    XTaskQueueCloseHandle(queue);
    writeln!(out, "async {:08x} canceled reused", results[0].1)
}

fn dump_files(path: &Path, mut expected: &[u8], out: &mut impl Write) -> io::Result<()> {
    use larp_hle::modules::files;
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
    use std::ptr::{null, null_mut};
    use windows_sys::Win32::Foundation::{
        CloseHandle, ERROR_INVALID_HANDLE, GENERIC_READ, GetLastError, INVALID_HANDLE_VALUE,
    };
    use windows_sys::Win32::Storage::FileSystem::{FILE_SHARE_READ, OPEN_EXISTING};
    const DIRECTORY: u32 = 0x10;
    const INVALID_ATTRIBUTES: u32 = u32::MAX;
    let path = std::path::absolute(path)?;
    let filename = path.file_name().unwrap();
    files::mount_at('q', path.parent().unwrap());
    let file: Vec<u16> = "Q:"
        .encode_utf16()
        .chain(filename.encode_wide())
        .chain([0])
        .collect();
    let directory: Vec<u16> = "q:\\".encode_utf16().chain([0]).collect();
    let missing: Vec<u16> = "Q:/"
        .encode_utf16()
        .chain(filename.encode_wide())
        .chain("/child".encode_utf16())
        .chain([0])
        .collect();
    let attributes = files::GetFileAttributesW(file.as_ptr());
    let directory = files::GetFileAttributesW(directory.as_ptr());
    assert!(attributes != INVALID_ATTRIBUTES && attributes & DIRECTORY == 0);
    assert!(directory != INVALID_ATTRIBUTES && directory & DIRECTORY != 0);
    assert_eq!(
        files::GetFileAttributesW(missing.as_ptr()),
        INVALID_ATTRIBUTES
    );
    let open = |path: &[u16]| {
        files::CreateFileW(
            path.as_ptr(),
            GENERIC_READ,
            FILE_SHARE_READ,
            null(),
            OPEN_EXISTING,
            0,
            null_mut(),
        )
    };
    let raw = open(&file);
    assert_ne!(raw, INVALID_HANDLE_VALUE);
    // SAFETY: CreateFileW transferred ownership of the handle.
    let handle = unsafe { OwnedHandle::from_raw_handle(raw) };
    loop {
        let mut buffer = [0u8; 256];
        let mut count = 0;
        assert_ne!(
            files::ReadFile(
                handle.as_raw_handle(),
                buffer.as_mut_ptr(),
                256,
                &mut count,
                null_mut()
            ),
            0
        );
        assert_eq!(&buffer[..count as usize], &expected[..count as usize]);
        expected = &expected[count as usize..];
        if count == 0 {
            break;
        }
    }
    assert!(expected.is_empty());
    let absent = open(&missing);
    // SAFETY: reads the current thread's error immediately after the call.
    let open_error = unsafe { GetLastError() };
    if absent != INVALID_HANDLE_VALUE {
        // SAFETY: a successful open transferred ownership.
        unsafe { CloseHandle(absent) };
        panic!("child of a file unexpectedly opened");
    }
    let mut byte = 0;
    let mut count = 1;
    let failed = files::ReadFile(INVALID_HANDLE_VALUE, &mut byte, 1, &mut count, null_mut());
    let read_error = unsafe { GetLastError() };
    assert_ne!(open_error, 0);
    assert_eq!((failed, read_error, count), (0, ERROR_INVALID_HANDLE, 0));
    writeln!(out, "files open read eof {open_error} {read_error}")
}

fn dump_pcm_conversion(out: &mut impl Write) -> io::Result<()> {
    use larp_hle::modules::apu;
    use std::{mem::MaybeUninit, ptr::null_mut, slice};

    // The title-facing structs have private fields. These mirror their ABI.
    #[repr(C, packed)]
    struct Id(u32, u32, u32, u32, u64);
    #[repr(C, packed)]
    struct Activate(Id, u32, u32, *const u8, f32, u32, *mut u8);
    #[repr(C, packed)]
    struct Process(Id, f32, f32, u32, u32, u32, *const u8, u32, *mut u8);
    #[repr(C, packed)]
    struct ResultData(
        Id,
        u32,
        u64,
        u64,
        i32,
        u32,
        u32,
        *mut u8,
        f32,
        u32,
        *const u8,
    );
    const {
        assert!(size_of::<Id>() == size_of::<apu::CommandId>());
        assert!(size_of::<ResultData>() == size_of::<apu::ApuResult>());
        assert!(size_of::<[u32; 6]>() == size_of::<apu::ConnectInput>());
        assert!(size_of::<[*mut u8; 2]>() == size_of::<apu::ConnectOutput>());
    }

    let config = [3u32, 1, 1, 4096, 256, 4];
    let mut buffers = [null_mut::<u8>(); 2];
    let mut handle = null_mut();
    assert_eq!(
        apu::XApuConnect(
            config.as_ptr().cast(),
            buffers.as_mut_ptr().cast(),
            &mut handle
        ),
        0
    );
    // SAFETY: the connection owns 4096 writable bytes split into two halves.
    let (input, output) = unsafe {
        let memory = slice::from_raw_parts_mut(buffers[0], 4096);
        memory.split_at_mut(2048)
    };
    for (i, frame) in input.chunks_exact_mut(8).take(200).enumerate() {
        frame[..4].copy_from_slice(&(i as f32).to_le_bytes());
        frame[4..].copy_from_slice(&(-(i as f32)).to_le_bytes());
    }
    let process_output = output.as_mut_ptr();
    let mut process = Process(
        Id(3, 0, 2, 0, 0x5678),
        0.125,
        1.5,
        0,
        200,
        1600,
        input.as_ptr(),
        2048,
        process_output,
    );
    let activate = Activate(
        Id(1, 0, 1, 0, 0x1234),
        2,
        0,
        std::ptr::null(),
        1.0,
        0,
        null_mut(),
    );
    let mut run = |id: &Id| -> io::Result<()> {
        let mut total = 0;
        let mut result = MaybeUninit::<ResultData>::uninit();
        assert_eq!(
            apu::XApuEnqueueCommand(handle, (&raw const *id).cast(), &mut total),
            0
        );
        assert_eq!(
            apu::XApuDequeueResult(handle, result.as_mut_ptr().cast()),
            0
        );
        // SAFETY: a successful dequeue initialized the entire packed result.
        let ResultData(
            Id(kind, stream, sequence, options, context),
            state,
            data,
            _,
            error,
            frames,
            bytes,
            _,
            pitch,
            _,
            _,
        ) = unsafe { result.assume_init() };
        assert_eq!(
            (kind, stream, sequence, options, context),
            (id.0, id.1, id.2, id.3, id.4)
        );
        assert_eq!(error, 0);
        assert!(bytes <= 2048 && bytes % 4 == 0);
        writeln!(
            out,
            "apu {total} {state} {data} {frames} {bytes} {:08x}",
            pitch.to_bits()
        )?;
        // SAFETY: the result length was checked against the second half of the allocation.
        let pcm = unsafe { slice::from_raw_parts(process_output, bytes as usize) };
        for &sample in pcm.as_chunks::<4>().0 {
            writeln!(out, "{:08x}", u32::from_le_bytes(sample))?;
        }
        Ok(())
    };
    let result = (|| {
        run(&activate.0)?;
        run(&process.0)?;
        process.0.2 += 1;
        run(&process.0)?;
        process.0.2 += 1;
        process.0.3 = 2;
        process.5 = 0;
        run(&process.0)
    })();
    assert_eq!(apu::XApuDisconnect(handle), 0);
    result
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = std::env::args_os()
        .nth(1)
        .ok_or("usage: hle-dump MANIFEST [RAW_OPUS_PACKET]")?;
    let manifest = std::fs::read_to_string(&path)?;
    let title = Title::from_manifest(&manifest);
    let mut out = io::stdout().lock();
    writeln!(
        out,
        "{:08x}\n{}\n{}",
        title.id, title.storage_bytes, title.store_id
    )?;
    let mut buffer = std::ptr::null_mut();
    let mut address = 0;
    assert_eq!(audio::ApuAlloc(&mut buffer, &mut address, 256, 128, 1), 0);
    // SAFETY: ApuAlloc returned a 256-byte block above.
    let interior = unsafe { buffer.cast::<u8>().add(64) };
    writeln!(
        out,
        "{address:08x} {:08x}",
        audio::ApuMapVirtualAddress(interior.cast())
    )?;
    audio::ApuFree(buffer);
    let mut mode = 1;
    larp_hle::firstperson::set(true);
    // SAFETY: this test owns the mode and calls selecting on one thread.
    unsafe { larp_hle::firstperson::selecting(&mut mode) };
    write!(out, "{mode} ")?;
    larp_hle::firstperson::set(false);
    // SAFETY: the same live mode remains exclusively owned by this test.
    unsafe { larp_hle::firstperson::selecting(&mut mode) };
    writeln!(out, "{mode}")?;
    // The title-facing structure fields are private in larp-hle. Build the
    // same input buffers through their documented C layouts.
    use larp_hle::modules::dsp;
    #[repr(C, packed)]
    struct Desc {
        kind: u32,
        options: u32,
        frames: u32,
        channels: u32,
        ir_floats: u32,
        ir: *const f32,
    }
    #[repr(C)]
    struct Command {
        gains: [f32; 2],
        input: *const f32,
        output: *mut f32,
        reserved: u64,
    }
    const {
        assert!(size_of::<Desc>() == size_of::<dsp::StreamDesc>());
    }
    const {
        assert!(size_of::<Command>() == size_of::<dsp::Command>());
    }
    let mut memory = [0u8; 0x10000];
    let mut ir = [0.0f32; 2048];
    ir[8] = 1.0;
    let mut samples = [0.0f32; 1024];
    samples[0] = 1.0;
    let mut output = [0.0f32; 1024];
    let mut engine = std::ptr::null_mut();
    let mut stream = std::ptr::null_mut();
    let mut status = std::ptr::null();
    let desc = Desc {
        kind: 1,
        options: 0,
        frames: 1024,
        channels: 1,
        ir_floats: 2048,
        ir: ir.as_ptr(),
    };
    let command = Command {
        gains: [0.25, 0.75],
        input: samples.as_ptr(),
        output: output.as_mut_ptr(),
        reserved: 0,
    };
    let mut ticket = 0;
    assert_eq!(
        dsp::XDspConnectWithMaximumStreamLimit(
            memory.as_mut_ptr().cast(),
            0x10000,
            1,
            1,
            1,
            &mut engine
        ),
        0
    );
    assert_eq!(
        dsp::XDspActivate(engine, (&raw const desc).cast(), &mut status, &mut stream),
        0
    );
    assert_eq!(
        dsp::XDspSubmitCommand(stream, (&raw const command).cast(), &mut ticket),
        0
    );
    writeln!(out, "{ticket}")?;
    for sample in output {
        writeln!(out, "{:08x}", sample.to_bits())?;
    }
    assert_eq!(dsp::XDspDeactivate(stream), 0);
    assert_eq!(dsp::XDspDisconnect(engine), 0);
    dump_pcm_conversion(&mut out)?;
    let sleep = larp_hle::registry()
        .iter()
        .find(|module| module.name == "waits" && module.serves("kernel32.dll"))
        .and_then(|module| module.exports.iter().find(|entry| entry.name == "Sleep"))
        .ok_or("missing HLE Sleep export")?;
    // SAFETY: this is the registered system-ABI Sleep export, which accepts milliseconds.
    let invoke: extern "system" fn(u32) = unsafe { std::mem::transmute(sleep.address) };
    invoke(0);
    larp_hle::runtime::set_main_image(1);
    invoke(1);
    larp_hle::runtime::set_main_image(0);
    writeln!(out, "sleep 2")?;
    dump_files(Path::new(&path), manifest.as_bytes(), &mut out)?;
    dump_async(&mut out)?;
    let packet = match std::env::args_os().nth(2) {
        Some(path) => std::fs::read(path)?,
        None => vec![0xf8, 0xff, 0xfe],
    };
    if packet.is_empty() || packet.len() > 65535 {
        return Err("invalid raw Opus packet length".into());
    }
    let mut decoder = opus_pure::OpusDecoder::new(48000, 1)?;
    let mut pcm = [0.0; 5760];
    let capacity = pcm.len();
    let frames = decoder.decode(&packet, capacity, &mut pcm)?;
    writeln!(out, "opus\n{frames}")?;
    for sample in &pcm[..frames] {
        writeln!(out, "{:08x}", sample.to_bits())?;
    }
    Ok(())
}
