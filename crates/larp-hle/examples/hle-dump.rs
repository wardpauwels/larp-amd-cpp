use larp_hle::modules::audio;
use larp_hle::runtime::Title;
use std::io::{self, Write};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let path = std::env::args_os()
        .nth(1)
        .ok_or("usage: hle-dump MANIFEST [RAW_OPUS_PACKET]")?;
    let title = Title::from_manifest(&std::fs::read_to_string(path)?);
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
    writeln!(out, "{frames}")?;
    for sample in &pcm[..frames] {
        writeln!(out, "{:08x}", sample.to_bits())?;
    }
    Ok(())
}
