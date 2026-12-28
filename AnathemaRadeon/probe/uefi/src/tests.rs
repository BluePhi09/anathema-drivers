// SPDX-License-Identifier: MIT
use crate::{images, Images};

fn fixture() -> [u8; 1024] {
    let mut data = [0u8; 1024];
    for h in data.chunks_mut(512) {
        h[..2].copy_from_slice(&[0x55, 0xaa]);
        h[24] = 32;
        h[32..36].copy_from_slice(b"PCIR");
        h[42] = 24;
        h[48] = 1;
    }
    let efi = &mut data[512..];
    efi[4..6].copy_from_slice(&[0xf1, 0xe]);
    efi[10..12].copy_from_slice(&[0x64, 0x86]);
    efi[52] = 3;
    efi[53] = 128;
    data
}

#[test]
fn chain_and_padding() {
    let mut d = fixture();
    assert_eq!(
        images(&d),
        Some(Images {
            total: 2,
            efi: 1,
            x64: 1
        })
    );
    d[512 + 10] = 0;
    assert_eq!(images(&d).unwrap().x64, 0);
    d[53] = 128;
    assert_eq!(
        images(&d),
        Some(Images {
            total: 1,
            efi: 0,
            x64: 0
        })
    );
}

#[test]
fn incomplete_headers_never_count() {
    let d = fixture();
    for n in 0..d.len() {
        assert!(images(&d[..n]).is_none());
    }
    for (off, val) in [
        (24, 0),
        (25, 255),
        (32, 0),
        (42, 20),
        (43, 2),
        (48, 0),
        (49, 1),
        (512, 0),
        (516, 0),
        (512 + 53, 0),
    ] {
        let mut bad = d;
        bad[off] = val;
        assert!(images(&bad).is_none(), "{off}");
    }
}

#[test]
fn pcir_must_fit_its_own_image() {
    let mut d = fixture();
    d[24..26].copy_from_slice(&510u16.to_le_bytes());
    d.copy_within(32..56, 510);
    assert!(images(&d).is_none());
}

#[test]
fn pci_header_must_follow_the_rom_header() {
    // The PCIR signature and fields are otherwise valid at either offset.
    for off in [16usize, 26] {
        let mut d = [0u8; 512];
        d[..2].copy_from_slice(&[0x55, 0xaa]);
        d[24] = off as u8;
        d[off..off + 4].copy_from_slice(b"PCIR");
        d[off + 10] = 22;
        d[off + 16] = 1;
        d[off + 21] = 128;
        assert_eq!(images(&d).is_some(), off == 26);
    }
}
