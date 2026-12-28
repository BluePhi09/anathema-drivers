// SPDX-License-Identifier: MIT
#![no_std]

// Walk the option ROM images already copied by UEFI. We only want to
// distinguish a missing EFI image from a driver which published no GOP.
// Do not decompress, load or execute code from the ROM.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Images {
    pub total: usize,
    pub efi: usize,
    pub x64: usize,
}

pub fn images(mut data: &[u8]) -> Option<Images> {
    let mut result = Images::default();
    loop {
        let h = data.get(..26)?;
        if h[..2] != [0x55, 0xaa] {
            return None;
        }
        let off = u16::from_le_bytes([h[24], h[25]]) as usize;
        if off < 26 {
            return None;
        }
        let pci = data.get(off..off + 22)?;
        if &pci[..4] != b"PCIR" {
            return None;
        }
        let bytes = u16::from_le_bytes([pci[16], pci[17]]) as usize * 512;
        let len = u16::from_le_bytes([pci[10], pci[11]]) as usize;
        if len < 22 || off + len > bytes || bytes > data.len() {
            return None;
        }
        result.total += 1;
        if pci[20] == 3 {
            if h[4..8] != [0xf1, 0x0e, 0, 0] {
                return None;
            }
            result.efi += 1;
            if h[10..12] == [0x64, 0x86] {
                result.x64 += 1;
            }
        }
        if pci[21] & 128 != 0 {
            return Some(result);
        }
        data = &data[bytes..];
    }
}

#[cfg(test)]
mod tests;
