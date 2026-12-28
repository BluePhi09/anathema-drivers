// SPDX-License-Identifier: MIT
#![no_std]
#![no_main]

use uefi::{
    boot::{self, OpenProtocolAttributes, OpenProtocolParams},
    prelude::*,
    println,
    proto::{
        console::gop::{GraphicsOutput, PixelFormat},
        unsafe_protocol,
    },
};
use uefi_raw::protocol::pci::io::{PciIoProtocol as Raw, PciIoProtocolWidth as Width};

#[repr(transparent)]
#[unsafe_protocol(Raw::GUID)]
struct Pci(Raw);

fn params(handle: Handle) -> OpenProtocolParams {
    OpenProtocolParams {
        handle,
        agent: boot::image_handle(),
        controller: None,
    }
}

#[entry]
fn main() -> Status {
    println!("radeon-gop: start");
    if let Ok(handles) = boot::find_handles::<Pci>() {
        for h in handles {
            // SAFETY: query only while boot services and the protocol are live.
            // No driver is disconnected or installed by this application.
            let Ok(mut p) = (unsafe {
                boot::open_protocol::<Pci>(params(h), OpenProtocolAttributes::GetProtocol)
            }) else {
                continue;
            };
            let io = &mut p.0;
            let mut cfg = [0u32; 10];
            // SAFETY: aligned storage for exactly ten PCI config dwords.
            if unsafe { (io.pci.read)(io, Width::UINT32, 0, cfg.len(), cfg.as_mut_ptr().cast()) }
                != Status::SUCCESS
                || cfg[2] >> 24 != 3
            {
                continue;
            }
            println!(
                "radeon-gop: display {:04x}:{:04x} command={:04x} cfg14:10={:08x}:{:08x} ROM bytes={}",
                cfg[0] & 65535,
                cfg[0] >> 16,
                cfg[1] & 65535,
                cfg[5],
                cfg[4],
                io.rom_size
            );
            if cfg[0] == 0x744c1002 {
                println!(
                    "radeon-gop: 744c BAR4={:08x} BAR5={:08x} io_decode={} mem_decode={}",
                    cfg[8],
                    cfg[9],
                    cfg[1] & 1 != 0,
                    cfg[1] & 2 != 0
                );
            }
            if cfg[0] != 0x744c1002
                || io.rom_image.is_null()
                || !(1..=16 * 1024 * 1024).contains(&io.rom_size)
            {
                continue;
            }
            // SAFETY: EFI_PCI_IO_PROTOCOL provides a firmware-owned copy
            // of RomSize bytes valid until the controller is disconnected.
            let rom = unsafe {
                core::slice::from_raw_parts(io.rom_image.cast::<u8>(), io.rom_size as usize)
            };
            println!(
                "radeon-gop: 744c image headers {:?}",
                radeon_gop::images(rom)
            );
        }
    }
    match boot::find_handles::<GraphicsOutput>() {
        Ok(handles) => {
            println!("radeon-gop: GOP handles={}", handles.len());
            for h in handles {
                // SAFETY: observe the active mode only. No modeset or pixel access.
                let Ok(mut g) = (unsafe {
                    boot::open_protocol::<GraphicsOutput>(
                        params(h),
                        OpenProtocolAttributes::GetProtocol,
                    )
                }) else {
                    continue;
                };
                let mode = g.current_mode_info();
                println!(
                    "radeon-gop: {:?} stride={} {:?}",
                    mode.resolution(),
                    mode.stride(),
                    mode.pixel_format()
                );
                if mode.pixel_format() != PixelFormat::BltOnly {
                    let mut fb = g.frame_buffer();
                    println!(
                        "radeon-gop: framebuffer={:p} bytes={}",
                        fb.as_mut_ptr(),
                        fb.size()
                    );
                }
            }
        }
        Err(e) => println!("radeon-gop: GOP lookup {:?}", e.status()),
    }
    println!("radeon-gop: done");
    boot::stall(core::time::Duration::from_secs(3));
    Status::SUCCESS
}
