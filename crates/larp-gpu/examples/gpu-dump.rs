//! Dump public title device ABI answers without running a title.
use larp_gpu::{device, object::Object};

#[derive(Clone, Copy, Default)]
#[repr(C)]
struct Desc {
    dimension: u32,
    alignment: u64,
    width: u64,
    height: u32,
    depth_or_array: u16,
    mips: u16,
    format: u32,
    samples: u32,
    quality: u32,
    layout: u32,
    flags: u32,
}

#[derive(Clone, Copy)]
#[repr(C)]
struct Desc1 {
    desc: Desc,
    mip_region: [u32; 3],
}

#[derive(Clone, Copy, Default)]
#[repr(C)]
struct Footprint {
    offset: u64,
    format: u32,
    width: u32,
    height: u32,
    depth: u32,
    pitch: u32,
}

#[derive(Default)]
#[repr(C)]
struct Allocation {
    size: u64,
    alignment: u64,
}

#[derive(Clone, Copy, Default)]
#[repr(C)]
struct Entry {
    offset: u64,
    alignment: u64,
    size: u64,
}

fn main() {
    let mut title = std::ptr::null();
    assert_eq!(
        device::create(std::ptr::null(), &0x0002_0004, &device::IID, &mut title),
        0
    );
    assert!(!title.is_null());

    // The title reads this same table from the first word of the COM object.
    // These slots and signatures are the public title ABI.
    unsafe {
        let table = *title.cast::<*const *const ()>();
        let feature: extern "system" fn(*const Object, u32, *mut u32, u32) -> i32 =
            std::mem::transmute(*table.add(13));
        let stride: extern "system" fn(*const Object, u32) -> u32 =
            std::mem::transmute(*table.add(15));
        let footprints: extern "system" fn(
            *const Object,
            *const Desc,
            u32,
            u32,
            u64,
            *mut Footprint,
            *mut u32,
            *mut u64,
            *mut u64,
        ) = std::mem::transmute(*table.add(38));
        let allocate: extern "system" fn(
            *mut Allocation,
            *const Object,
            u32,
            u32,
            *const Desc1,
            *mut Entry,
        ) -> *mut Allocation = std::mem::transmute(*table.add(108));

        let mut options = [0; 16];
        assert_eq!(feature(title, 0, options.as_mut_ptr(), 64), 0);
        print!("options");
        for value in options {
            print!(" {value}");
        }
        println!();

        print!("strides");
        for kind in 0..5 {
            print!(" {}", stride(title, kind));
        }
        println!();

        let cbv: extern "system" fn(*const Object, *const u32, u64) =
            std::mem::transmute(*table.add(17));
        let srv: extern "system" fn(*const Object, *const Object, *const u32, u64) =
            std::mem::transmute(*table.add(18));
        let mut descriptor = [0u32; 8];
        let handle = descriptor.as_mut_ptr() as u64;
        for size in [256, 16384, 16385] {
            let desc = [0x98765400, 0x1234, size, 0];
            cbv(title, desc.as_ptr(), handle);
            println!(
                "cbv {size} {} {} {}",
                descriptor[0], descriptor[1], descriptor[2]
            );
        }
        for _ in 0..2 {
            srv(title, std::ptr::null(), std::ptr::null(), handle);
            println!("srv {} {} {}", descriptor[0], descriptor[1], descriptor[2]);
        }

        let placed: extern "system" fn(*const Object, *const u32, *const u32, u64) =
            std::mem::transmute(*table.add(70));
        let mut placed_buffer = [0; 14];
        placed_buffer[..5].copy_from_slice(&[1, 0xabcdef00, 0, 0, 4096]);
        let mut placed_desc = [0; 16];
        placed_desc[..12].copy_from_slice(&[
            39, 1, 5768, 0x87654321, 0, 0, 32, 0, 1, 0xdeadbeef, 0x76543210, 0x45,
        ]);
        placed(title, placed_buffer.as_ptr(), placed_desc.as_ptr(), handle);
        println!(
            "placed {} {} {}",
            descriptor[0], descriptor[1], descriptor[2]
        );
        placed_desc[3] = 0;
        placed_desc[9] = 0;
        placed_buffer[1] = 0;
        placed(title, placed_buffer.as_ptr(), placed_desc.as_ptr(), handle);
        println!(
            "placed {} {} {}",
            descriptor[0], descriptor[1], descriptor[2]
        );

        let texture = Desc {
            dimension: 3,
            width: 7,
            height: 5,
            depth_or_array: 1,
            mips: 2,
            format: 71,
            samples: 1,
            ..Default::default()
        };
        let mut layouts = [Footprint::default(); 3];
        let mut rows = [0; 3];
        let mut row_sizes = [0; 3];
        let mut total = 0;
        footprints(
            title,
            &texture,
            0,
            2,
            13,
            layouts.as_mut_ptr(),
            rows.as_mut_ptr(),
            row_sizes.as_mut_ptr(),
            &mut total,
        );
        println!("upload {total}");
        for index in 0..2 {
            let item = layouts[index];
            println!(
                "{} {} {} {} {} {} {}",
                item.offset,
                item.width,
                item.height,
                item.depth,
                item.pitch,
                rows[index],
                row_sizes[index]
            );
        }
        footprints(
            title,
            &texture,
            2,
            1,
            0,
            layouts.as_mut_ptr(),
            rows.as_mut_ptr(),
            row_sizes.as_mut_ptr(),
            &mut total,
        );
        println!(
            "invalid {total} {} {} {}",
            layouts[0].offset, rows[0], row_sizes[0]
        );

        let buffer = Desc {
            dimension: 1,
            width: 65537,
            ..Default::default()
        };
        let descs = [
            Desc1 {
                desc: buffer,
                mip_region: [0; 3],
            },
            Desc1 {
                desc: texture,
                mip_region: [0; 3],
            },
        ];
        let mut allocation = Allocation::default();
        let mut each = [Entry::default(); 2];
        allocate(
            &mut allocation,
            title,
            0,
            2,
            descs.as_ptr(),
            each.as_mut_ptr(),
        );
        println!("allocation {} {}", allocation.size, allocation.alignment);
        for entry in each {
            println!("{} {} {}", entry.offset, entry.alignment, entry.size);
        }
    }
}
