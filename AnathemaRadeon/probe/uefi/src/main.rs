// SPDX-License-Identifier: MIT
#![no_std]
#![no_main]

use core::{
    fmt::{self, Write},
    ptr,
};
use uefi_raw::{
    protocol::{
        console::{
            GraphicsOutputModeInformation, GraphicsOutputProtocol as Gop, GraphicsPixelFormat,
        },
        pci::io::{PciIoProtocol as Raw, PciIoProtocolWidth as Width},
    },
    table::{boot::BootServices, system::SystemTable},
    Guid, Handle, Status,
};

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    loop {
        core::hint::spin_loop()
    }
}

// Only ASCII diagnostic strings. Reserve the last unit for the terminator.
struct Line([u16; 256], usize);
impl Write for Line {
    fn write_str(&mut self, s: &str) -> fmt::Result {
        for b in s.bytes() {
            if self.1 >= self.0.len() - 1 {
                return Err(fmt::Error);
            }
            self.0[self.1] = u16::from(b);
            self.1 += 1;
        }
        Ok(())
    }
}

fn visit(
    bs: &BootServices,
    guid: &Guid,
    mut f: impl FnMut(*mut core::ffi::c_void),
) -> Result<usize, Status> {
    let mut list: [Handle; 128] = [ptr::null_mut(); 128];
    let mut size = size_of_val(&list);
    // SAFETY: ByProtocol (2), fixed handle buffer and its exact byte capacity.
    let st = unsafe { (bs.locate_handle)(2, guid, ptr::null(), &mut size, list.as_mut_ptr()) };
    if st != Status::SUCCESS {
        return Err(st);
    }
    let count = size / size_of::<Handle>();
    for &h in list.iter().take(count) {
        let mut p = ptr::null_mut();
        // SAFETY: handles came from this protocol lookup. Query only during boot.
        if unsafe { (bs.handle_protocol)(h, guid, &mut p) } == Status::SUCCESS && !p.is_null() {
            f(p);
        }
    }
    Ok(count)
}

/// # Safety
/// Called by UEFI with a live system table before ExitBootServices.
#[no_mangle]
pub unsafe extern "efiapi" fn efi_main(_: Handle, table: *mut SystemTable) -> Status {
    let table = &*table;
    let bs = &*table.boot_services;
    let out = table.stdout;
    if out.is_null() {
        return Status::UNSUPPORTED;
    }
    macro_rules! line {
        ($($args:tt)*) => {{
            let mut text = Line([0; 256], 0);
            let _ = write!(text, $($args)*);
            let _ = text.write_str("\r\n");
            let _ = ((*out).output_string)(out, text.0.as_ptr());
        }}
    }
    line!("radeon-gop: start");
    if let Err(st) = visit(bs, &Raw::GUID, |p| {
        // SAFETY: handle_protocol returned the PCI I/O interface.
        let io = p.cast::<Raw>();
        let read = (*io).pci.read;
        let mut cfg = [0u32; 10];
        // SAFETY: aligned storage for exactly ten PCI config dwords.
        if unsafe { read(io, Width::UINT32, 0, cfg.len(), cfg.as_mut_ptr().cast()) }
            != Status::SUCCESS
            || cfg[2] >> 24 != 3
        {
            return;
        }
        line!(
            "radeon-gop: display {:04x}:{:04x} command={:04x} cfg14:10={:08x}:{:08x} ROM bytes={}",
            cfg[0] & 65535,
            cfg[0] >> 16,
            cfg[1] & 65535,
            cfg[5],
            cfg[4],
            (*io).rom_size
        );
        if cfg[0] == 0x744c1002 {
            line!(
                "radeon-gop: 744c BAR4={:08x} BAR5={:08x} io_decode={} mem_decode={}",
                cfg[8],
                cfg[9],
                cfg[1] & 1 != 0,
                cfg[1] & 2 != 0
            );
        }
        if cfg[0] != 0x744c1002
            || (*io).rom_image.is_null()
            || !(1..=16 * 1024 * 1024).contains(&(*io).rom_size)
        {
            return;
        }
        // SAFETY: EFI_PCI_IO_PROTOCOL provides a firmware-owned copy
        // of RomSize bytes valid until the controller is disconnected.
        let rom = unsafe {
            core::slice::from_raw_parts((*io).rom_image.cast::<u8>(), (*io).rom_size as usize)
        };
        line!(
            "radeon-gop: 744c image headers {:?}",
            radeon_gop::images(rom)
        );
    }) {
        line!("radeon-gop: PCI lookup {st:?}");
    }
    match visit(bs, &Gop::GUID, |p| {
        // SAFETY: the GOP owns both mode structures for the current mode.
        let Some(mode) = (*p.cast::<Gop>()).mode.as_ref() else {
            return;
        };
        if mode.size_of_info < size_of::<GraphicsOutputModeInformation>() {
            return;
        }
        let Some(info) = mode.info.as_ref() else {
            return;
        };
        line!(
            "radeon-gop: ({}, {}) stride={} {:?}",
            info.horizontal_resolution,
            info.vertical_resolution,
            info.pixels_per_scan_line,
            info.pixel_format
        );
        if info.pixel_format != GraphicsPixelFormat::PIXEL_BLT_ONLY {
            line!(
                "radeon-gop: framebuffer={:#x} bytes={}",
                mode.frame_buffer_base,
                mode.frame_buffer_size
            );
        }
    }) {
        Ok(n) => line!("radeon-gop: GOP handles={n}"),
        Err(st) => line!("radeon-gop: GOP lookup {st:?}"),
    }
    line!("radeon-gop: done");
    let _ = (bs.stall)(3_000_000);
    Status::SUCCESS
}
