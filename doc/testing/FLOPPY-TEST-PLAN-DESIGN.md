# Floppy controller library test plan (src/upd765)

The library models the NEC uPD765A/B floppy disk controller, its drives and the
DSK/EDSK disk images. It has no VHDL counterpart: the oracle of each row is the
source its description cites by short name, listed in `src/upd765/README.md`
(data sheet, measurements and test results on real machines, the format
descriptions). The suites use the C++ standard library alone and run on every
target; `make upd765-standalone-check` also builds them outside the source tree.

The interface in the emulator (the +3 ports on the KS3 board) is tested by
`plus3_floppy_test` (rows K3F-*, a real `Emulator`, disks made by code, oracle
the VHDL) and by `floppy_menu_test` (rows K3G-*, the GUI), both in the last two
sections, and by the regression rows `floppy-boot-func`, `floppy-basic-func` and
`floppy-cli-func` (the last covers the command-line refusals).

## Controller layer (`upd765_controller_test`)

| ID | What it checks |
|---|---|
| F7C-RST-01 | after RESET: MSR 80, INT and DRQ low (NEC83 p.461) |
| F7C-RST-02 | RESET keeps the SPECIFY step time (NEC83 p.461) |
| F7C-RST-03 | a ready drive interrupts again after RESET; SIS gives C0 00 (NEC83) |
| F7C-RST-04 | nothing ready: SIS gives 80 four times (KT poweron) |
| F7C-RST-05 | RESET mid-read: MSR 80 and no result (NEC83 p.461) |
| F7C-RST-06 | one cause per unit, its latest state: C8 00 CA 00 80 80 (KT poweron) |
| F7C-RST-07 | new chip: MSR 80, data 00, step time 16 x 8192 (KT poweron) |
| F7C-RST-08 | new chip is in DMA mode: polled FORMAT overruns, 40 10 00 (KT) |
| F7C-DEC-01 | bytes each command takes (NEC83 p.466-467) |
| F7C-DEC-02 | every other code answers one byte 80, no INT (NEC83 p.474) |
| F7C-DEC-03 | 03 04 07 08 0F with an upper bit are invalid (KT gen) |
| F7C-DEC-04 | VERSION: 80 on a 765A, 90 on a 765B, upper bits free (NEC87 5-9) |
| F7C-REG-01 | after 42h the status is 10h, then 90h after 242 clocks (HC) |
| F7C-REG-02 | data register after 42h reads 02h (6128 P51) |
| F7C-REG-03 | a write while a result byte waits is lost (HC) |
| F7C-REG-04 | after each result byte but the last: 50 10 10 50 D0 at 5..21 us (6128 FDC 1) |
| F7C-REG-05 | after the last result byte: 50 10 90 80 80 (6128 FDC 1) |
| F7C-REG-06 | end of execution: EXM falls, DIO rises 40 clocks later, RQM 40 after that; EXM never with RQM in the result phase (HC, KT plus3) |
| F7C-REG-07 | the handshake survives save and load and a rebase; a clock that cannot hold the read drops it |
| F7C-REG-08 | CB alone until the head is loaded, then EXM, DIO 40 clocks later for a reading command, READ ID included; CB alone in DMA mode (HC; KT seek, read id) |
| F7C-REG-09 | a program that waits for EXM sees it when the sector is missing |
| F7C-REG-10 | after the last result byte the seek bit of another unit stays through the handshake |
| F7C-REG-11 | READ DATA: EXM falls 360 clocks after the last CRC byte, the result 80 later (KT fdc_time) |
| F7C-REG-12 | a write of the data register serves a byte on offer: the READ goes to its end with no overrun (KT fdc_time) |
| F7C-REG-13 | a rebase keeps the instant the status changes: CB after a SEEK |
| F7C-SIS-01 | SIS with nothing pending: 80 alone, no INT (NEC83 p.474) |
| F7C-SIS-02 | seek ends by unit: 20 01, 21 02, 22 03 (KT seek) |
| F7C-SIS-03 | D0B stays until the ST0 byte is read (NEC83 p.473) |
| F7C-SIS-04 | a seek replaces the pending ready change (KT gen) |
| F7C-POL-01 | READY rising and falling: C0, then C8 (NEC83 p.474 table 5) |
| F7C-POL-02 | no interrupt for a change between polls or during a command (NEC83) |
| F7C-SEK-01 | SRT A, 1 step: the pulse at 5520 (our split of 6128 P47), the end at 49152 + 6000 |
| F7C-SEK-02 | SRT A, 10 steps: 49152 clocks apart (6128 P47) |
| F7C-SEK-03 | step time SRT F: 8192, SRT 0: 131072 (NEC83 p.474) |
| F7C-SEK-04 | seek to the same cylinder: 20, no pulse (KT seek) |
| F7C-SEK-05 | seek on a drive not ready: 68 (KT seek) |
| F7C-SEK-06 | seek to 80: 20 50 after 80 pulses inward (KT seek) |
| F7C-SEK-07 | MSR during seeks: DnB only, 81 then 83 (NEC83 p.473) |
| F7C-SEK-08 | READ given after the last step pulse, before SE: it runs (NEC83 p.473) |
| F7C-SEK-09 | READ ID given while the seek steps runs at once: the cylinder where the head stands, and the seek goes on after it (KT seek; NEC87 5-5) |
| F7C-SEK-10 | CB stays 176 clocks after the last byte of SEEK and RECALIBRATE (HC; KT seek_busy sees it for the seek) |
| F7C-SEK-11 | READ DATA during two seeks: no unit gets a pulse, the track reads whole, the pulses due go out as the execution phase ends and both seeks end at NCN (NEC87 5-5; AN8) |
| F7C-SEK-12 | WRITE DATA during a seek changes the track under the head and no other, and the seek ends at NCN (NEC87 5-5; AN8) |
| F7C-SEK-13 | a recalibrate gets no pulse in an execution phase either; a pulse not yet due at its end keeps its time (NEC87 5-5; our choice) |
| F7C-SEK-14 | a READ in DMA mode during two seeks holds their pulses too (NEC87 5-5) |
| F7C-REC-01 | recalibrate from 5: 5 pulses outward, 20 00 (NEC83 p.474) |
| F7C-REC-02 | TRACK0 never: 77 pulses, 70 00 (NEC83 p.474, KT) |
| F7C-REC-03 | READY lost during a recalibrate: 78 (KT seek) |
| F7C-SDS-01 | ST3 from the lines: 30 20 10 60 28 A0 (NEC83 p.476, KT) |
| F7C-SDS-02 | ST3 echoes HD, US1, US0 (NEC83 p.476) |
| F7C-RD-01 | one sector, no TC, EOT = R: 512 bytes, 40 80 00, R stays (KT read) |
| F7C-RD-02 | three sectors to EOT: 1, 2, 3; R = 3 (KT read) |
| F7C-RD-03 | TC in sector 2: 00 00 00 R = 3; its CRC is still checked (NEC83 p.471) |
| F7C-RD-04 | TC at EOT without MT: C+1, R = 1 (NEC83 p.471) |
| F7C-RD-05 | MT, TC at EOT on head 0: H flipped, R = 1 (NEC83 p.471) |
| F7C-RD-06 | MT, TC at EOT on head 1: C+1, H flipped, R = 1 (NEC83 p.471) |
| F7C-RD-07 | MT over both heads without TC: 44 80 00, H = 1, R = EOT (KT read) |
| F7C-RD-08 | F8 mark without SK: transferred, then ends; 00 00 40 / 40 80 40 (NEC83) |
| F7C-RD-09 | SK: the F8 sector is passed over, CM stays set (NEC83 p.470) |
| F7C-RD-10 | READ DELETED: FB is the other mark, with and without SK (NEC83 p.471) |
| F7C-RD-11 | data CRC error: all the bytes, 40 20 20, no next sector (KT read) |
| F7C-RD-12 | ID CRC error on the sector asked: no bytes, 40 20 00 (6128) |
| F7C-RD-13 | sector not there: 40 04 00 at the second index hole (6128 P45) |
| F7C-RD-14 | no address mark: 40 01 00 at the second index hole (KT write) |
| F7C-RD-15 | another C: 40 04 10; C = FF on the disk: 40 04 02 (NEC83 p.476) |
| F7C-RD-18 | not ready at the start: 48 00 00 and the command's ID (KT read) |
| F7C-RD-19 | READY lost between sectors: 48 00 00 with the next R (KT read) |
| F7C-RD-21 | FM read of an MFM track: 40 01 00 (KT write) |
| F7C-RD-16 | data mark at 24, 28, 30, 41, 43: missed, missed, read, read, missed (6128 P44) |
| F7C-RD-17 | the index hole between an ID and its data mark changes nothing (6128 P45) |
| F7C-RD-20 | MFM, N = 0: 80 bytes whatever DTL, the CRC good over 128 (6128 P46) |
| F7C-RD-22 | head load, HLT 1: the search starts after 16384 clocks, with the head still down after 270 (NEC83 p.474, HC) |
| F7C-RD-23 | FM, N = 0, DTL 30h: 48 bytes, the CRC good over 128 (NEC83 p.470) |
| F7C-RD-24 | no data mark after the window: the index hole gives ND, another ID MA and MD (6128 P45) |
| F7C-RD-25 | the hole inside the window changes nothing: the next ID gives MA and MD (6128 P45) |
| F7C-OVR-01 | no byte read: 40 10 00 after the sector (KT read) |
| F7C-OVR-02 | a byte every 31..32 us: all; 33, 34: bytes lost, data error, no overrun; 35, 48, 64: overrun (6128 P49) |
| F7C-OVR-03 | only the last byte unread: no overrun, 40 80 00 (NEC87 5-7) |
| F7C-OVR-04 | the same on a 765B: the overrun is reported, 40 10 00 (NEC87 5-7) |
| F7C-OVR-05 | read 127, 132, 140 clocks late: in time; a byte lost (data error); overrun (6128 P49) |
| F7C-WR-01 | one sector: FB, good CRC, 40 80 00, sync 22 bytes after the ID CRC |
| F7C-WR-02 | WRITE DELETED writes F8 (NEC83 p.471) |
| F7C-WR-03 | TC after 100 bytes: the rest of the sector is 00 (NEC83 p.471) |
| F7C-WR-04 | protected: 40 02 00, the command's ID, nothing written (KT wp) |
| F7C-WR-05 | FAULT on a write: 50 (NEC83 p.472) |
| F7C-WR-06 | no byte given: 40 10 00, the sector filled and good (KT write) |
| F7C-WR-07 | MFM, N = 0, DTL 40h: 64 bytes taken, 64 x 00, written one bit late so it reads back 40 01 01 (6128 P46) |
| F7C-RT-01 | READ TRACK: sectors as they come, EOT of them, ND (NEC83 p.471) |
| F7C-RT-02 | READ TRACK goes on past a data CRC error: DE DD (NEC83 p.471) |
| F7C-RT-03 | READ TRACK with no ID: 40 01 00 (NEC83 p.471) |
| F7C-RID-01 | READ ID: the next ID, 00 00 00 C H R N (KT gen) |
| F7C-RID-02 | an ID with a bad CRC is passed over (KT gen) |
| F7C-RID-03 | no ID: 44 01 00, C = PCN, H and N as last read (6128 P48), R = 01 (KT fdc_gen) |
| F7C-FMT-01 | FORMAT 9 x 512 GPL 52: the System 34 stream, 6050 bytes (NEC87 fig. 3) |
| F7C-FMT-02 | FORMAT result: C = PCN, H = 04, R = 09, N = 02 (6128 P48) |
| F7C-FMT-03 | FORMAT with GPL 0 lays a gap 3 of 256 bytes (KT format_GPL_all) |
| F7C-FMT-04 | a FORMAT longer than a turn ends after the last GAP3, past the hole (6128 P48) |
| F7C-FMT-05 | FORMAT protected: 40 02 00; not ready: 48 00 00 (KT fdctest3) |
| F7C-FMT-06 | FORMAT in FM: the System 3740 stream (NEC87 fig. 3) |
| F7C-SCN-01 | SCAN EQUAL, equal: hit, SH (NEC83 p.473) |
| F7C-SCN-02 | SCAN EQUAL, disk < CPU: SN (NEC83 p.473) |
| F7C-SCN-03 | SCAN EQUAL, disk > CPU: SN (NEC83 p.473) |
| F7C-SCN-04 | SCAN LOW, equal: hit, SH (NEC83 p.473) |
| F7C-SCN-05 | SCAN LOW, disk < CPU: hit (NEC83 p.473) |
| F7C-SCN-06 | SCAN LOW, disk > CPU: SN (NEC83 p.473) |
| F7C-SCN-07 | SCAN HIGH, equal: hit, SH (NEC83 p.473) |
| F7C-SCN-08 | SCAN HIGH, disk < CPU: SN (NEC83 p.473) |
| F7C-SCN-09 | SCAN HIGH, disk > CPU: hit (NEC83 p.473) |
| F7C-SCN-10 | FF from the CPU matches; FF on the disk is data (KT fdctest3) |
| F7C-SCN-11 | STP 2 over EOT: the next R is not found, ND (HC) |
| F7C-DMA-01 | DMA read with TC: DRQ per byte, MSR 10, 00 00 00 (NEC83 p.469, KT) |
| F7C-DMA-02 | DRQ unanswered: 40 10 00 (NEC83 p.470) |
| F7C-INT-01 | polled read: INT per byte and at the result, any access clears it |
| F7C-TC-01 | DMA write, TC with the last byte's DACK: it is written (NEC83 p.470) |
| F7C-TC-02 | DMA write, TC at byte 100: it is written, then 00 (NEC83 p.471) |
| F7C-TC-03 | polled write, TC at once after the last byte: it is written (NEC83 p.470) |
| F7C-TC-04 | scan, TC with the last byte: it is compared (NEC83 p.473) |
| F7C-TC-05 | scan, TC in a sector: up to that byte; before any byte: SN, never a hit |
| F7C-TC-06 | scan, TC between sectors: not satisfied, at once (NEC83 p.473) |
| F7C-TC-07 | read, TC between sectors: ends at once, R of the next (NEC83 p.471) |
| F7C-TC-08 | FORMAT by DMA: TC does not end it, the track is whole (NEC87 5-4) |
| F7C-TC-09 | scan, TC at once after a byte in a sector: it is compared, none asked after |
| F7C-TC-12 | TC while waiting for the index hole: ends at once |
| F7C-CLK-01 | run_until(kNever) when idle lets no time pass |
| F7C-CLK-02 | in execution and result phases too, and the command goes on |
| F7C-CLK-03 | near the end of the Clock every call returns and the state loads |
| F7C-CLK-04 | rebase() to 0 keeps the phase of the drive poll |
| F7C-CLK-05 | rebase() past the time limit: a state that loads, calls return |
| F7C-CLK-06 | rebase() from an instant behind the chip's time: from the chip's time |
| F7C-INT-02 | a pending cause holds INT until SENSE INTERRUPT takes it (NEC83 p.474) |
| F7C-DMA-03 | in non-DMA mode dma_read() and dma_write() take no byte |
| F7C-DMA-04 | in DMA mode a write of the data register does not serve a byte on offer |
| F7C-OVR-06 | 765A write, only the last byte missing: no overrun (NEC87 5-7) |
| F7C-OVR-07 | the same on a 765B: 40 10 00, the register value written (NEC87 5-7) |
| F7C-OVR-08 | a write of one byte, never given: no overrun on a 765A only (NEC87 5-7) |
| F7C-OVR-09 | 765A scan, the last byte missing: overrun all the same (NEC87 5-7) |
| F7C-OVR-10 | after an overrun INT is low until the result |
| F7C-OVR-11 | FM: a byte may wait 250 clocks (6128 P49, doubled for FM) |
| F7C-FLT-01 | FAULT raised during a data field: 50 at its end (NEC83 p.472) |
| F7C-FLT-02 | FAULT raised during FORMAT: 50 (NEC83 p.472) |
| F7C-NRD-01 | READY lost during FORMAT: 48 before the next sector (KT) |
| F7C-NRD-02 | READY lost as a sector ends: 48 at once, not at the next ID (KT) |
| F7C-NRD-03 | the same in READ TRACK (KT) |
| F7C-RT-04 | READ TRACK with EOT 0 reads on past one sector: EOT 0 = 256 (HC) |
| F7C-BUS-02 | cells before the instant asked count as one clock each, from then on |
| F7C-TIM-01 | clock steps of 1, 7, 1000 or one jump: same bytes, same instants |
| F7C-TIM-02 | 10^12 idle clocks: under 100 bus calls |
| F7C-TIM-03 | a `now` in the past counts as the last one |
| F7C-ST-01 | save and load before every poll: the run continues the same |
| F7C-ST-02 | a bad header, enum, count or time: load fails, the chip is unchanged |
| F7C-ST-05 | a search end over two waits ahead is refused; a past position is cheap |
| F7C-ST-06 | a state whose time is past the time limit is refused |
| F7C-ST-03 | 20,000 changed states, 50 calls each: no crash, bounded work |
| F7C-ST-07 | a state whose spare bytes are zero while a byte is on offer or wanted loads and the command goes on to its end |
| F7C-BUS-01 | end = start, kNever, marks before `from`: every command ends |
| F7C-END-01 | READ ID and WRITE DATA: the result comes 360 clocks after the end (HC) |

## Medium and image layer (`upd765_medium_test`)

| ID | What it checks |
|---|---|
| F7M-CRC-01 | the CRC after A1 A1 A1 is CDB4; of "123456789" 29B1 (CRC-CCITT) |
| F7M-CRC-02 | ID FE 00 00 01 02 carries CA 6F |
| F7M-CRC-03 | FB and 512 x E5 carry C4 0B |
| F7M-CRC-04 | F8 and 512 x E5 carry 65 6C |
| F7M-CRC-05 | FM ID FE 00 00 01 02 carries F2 81 (no A1) |
| F7M-TRK-01 | formatted 9 x 512 GAP3 52h: 6250 bytes, 9 sectors, 80 x 4E first |
| F7M-TRK-02 | weak bytes: the same pass gives the same values, another pass others |
| F7M-TRK-03 | a byte written on a weak one is plain, and the field varies no more |
| F7M-TRK-04 | a sector across the end of the track is decoded |
| F7M-TRK-05 | weak bytes: the first three passes all differ |
| F7M-DSK-01 | a 2 x 1 x 9 DSK: its sectors and data (DSKW) |
| F7M-DSK-02 | two sides: T0S0 T0S1 T1S0 T1S1 (DSKW) |
| F7M-DSK-03 | N = 6 stores 1800h per sector (DSKW) |
| F7M-EDS-01 | an unformatted track has no block in the file (DSKW) |
| F7M-EDS-02 | ST1/ST2 give the CRC and the marks: DE, DE+DD, CM, MA, MD, ND |
| F7M-EDS-03 | three copies: passes 0 to 3 give copies 1 2 3 1, each with its CRC (EDSKX) |
| F7M-EDS-04 | less data than the size: with DD the track goes on after it; without, filler, a good CRC and a note (EDSKX) |
| F7M-EDS-05 | more than the size, no multiple: CRC and GAP3 as stored, then the rest of the gap (EDSKX) |
| F7M-EDS-06 | Offset-Info: the IDs at their places, the track its length (EDSKX) |
| F7M-EDS-07 | 32 sectors of 128: the data follows a 512-byte header (EDSKX) |
| F7M-EDS-08 | OperaSoft's 32K sector: cut at the end of the longest track, the others whole with their gaps (SAM) |
| F7M-EDS-09 | one 8K sector with 6305 bytes stored: a track long enough for them (SAM) |
| F7M-EDS-10 | a high density track: a note, and no marks to read (DSKW) |
| F7M-EDS-11 | the Speedlock layout with one copy: bytes 336 to 511 weak, only with the option (SAM) |
| F7M-RND-01 | DSK read and written: equal but the creator |
| F7M-RND-02 | EDSK read and written: equal but the creator |
| F7M-RND-03 | copies: read and written, equal |
| F7M-RND-04 | short, long and error sectors and the 32K one: equal |
| F7M-RND-05 | Offset-Info, one entry of it unusable: equal; a DSK cannot hold it |
| F7M-RND-06 | 40 sectors of 128 and a 512-byte header: equal (EDSKX) |
| F7M-RND-07 | one sector written: only its data changes, the others keep their entry |
| F7M-RND-08 | a disk a DSK cannot hold: BadGeometry; Smallest writes an EDSK |
| F7M-RND-09 | the headers written at the published offsets (DSKW) |
| F7M-RND-10 | a write beside copies, a short and a long sector and offsets: only the written sector's data changes |
| F7M-RND-11 | the copies' sector written: one copy of the new data; stored GAP3 and positions stay |
| F7M-RND-12 | a written track keeps the sectors that never fitted on it |
| F7M-RND-13 | a track whose sectors moved: the Offset-Info entry gives the new places |
| F7M-RND-14 | a write behind an ID that stands in another sector's data leaves that one |
| F7M-RND-15 | stored gap bytes end where the next sector starts |
| F7M-RND-16 | a stored CRC stays in the file when its sector is written |
| F7M-RND-17 | a DSK saved as an EDSK: the same track, no sector read as copies |
| F7M-RND-18 | Smallest writes an EDSK when a DSK would drop copies |
| F7M-RND-19 | FM, a written track: the Offset-Info entry is in bytes |
| F7M-ST-01 | a disk through save_state and load_state: equal, writes and descriptions |
| F7M-ST-02 | a cut or changed state: nullopt, without large allocations |
| F7M-HOS-01 | every prefix of a DSK and an EDSK: an error, or a disk with notes |
| F7M-HOS-02 | cylinders 0, 129, 255; sides 0, 3, 255: BadGeometry |
| F7M-HOS-03 | track size 0, 1, FFFF; a size table past the file: notes |
| F7M-HOS-04 | N 255, 255 sectors, lengths FFFF: a bounded track and notes |
| F7M-HOS-05 | positions repeated, past the track, descending, or a cut block: ignored, the list order used |
| F7M-HOS-06 | 200,000 changed images: no crash, allocation under the bound |
| F7M-HOS-07 | 16 MiB + 1: TooLarge; 16 MiB is read |
| F7M-HOS-08 | sectors that run off the track: the disk still saves and loads |
| F7M-HOS-09 | every position past the end, no sector at all, 508 copies: bounded |
| F7M-HOS-10 | 20,000 changed protected images: read, written and read again |
| F7M-ST-03 | an ID position past the longest track: nullopt |
| F7M-ST-04 | copies, weak bytes and positions through save_state and load_state |
| F7M-ST-05 | a disk with copies and no positions keeps them through its state |
| F7M-ST-06 | copies closer together than a copy is long: nullopt |
| F7M-EDS-12 | a track is high density only when its sectors need over 6500 bytes |
| F7M-EDS-13 | a near miss of the Speedlock layout gets no weak bytes |
| F7M-EDS-14 | a good sector may run into the next one's sync, its CRC kept |
| F7M-EDS-15 | a sector longer than the way to the next one is cut there |
| F7M-EDS-16 | two sectors no track can hold: one is cut, both IDs are there |
| F7M-EDS-17 | FM: Offset-Info places the IDs, and copies are read in turn |
| F7M-EDS-18 | copies in a field that crosses the index hole |
| F7M-EDS-19 | DE without DD on a short sector: filled up, not run on |
| F7M-EDS-20 | stored gap bytes past the CRC give way to the next sector's sync |
| F7M-EDS-21 | the last sector leaves the first one's sync, cut short or not |
| F7M-EDS-22 | the last sector keeps its CRC where it runs into the first one's sync |
| F7M-EDS-23 | the last sector's stored gap bytes are on the track |

## All layers, with drives (`upd765_drive_test`)

| ID | What it checks |
|---|---|
| F7V-IDX-01 | the index hole comes every 800,000 clocks, and the angle is kept |
| F7V-RDY-01 | READY at the second index pulse after the motor starts |
| F7V-RDY-02 | a motor cut of 56 us keeps READY; after 5 ms it takes two index pulses (6128 P50) |
| F7V-RDY-03 | no disk: not ready; inserted with the motor on: two index pulses |
| F7V-STP-01 | 100 steps in stop at cylinder 83; 100 out at 0, where TRACK0 is on |
| F7V-RUN-01 | format, write nine sectors and read them back through the registers |
| F7V-RUN-02 | the disk so written, saved as a DSK and read again: equal |
| F7V-RUN-03 | the 8K sector with 6305 stored bytes: they read back, then 40 20 20 (SAM) |
| F7V-RUN-04 | a weak sector differs read by read, and reads the same from the same state |
| F7V-RUN-05 | each sector with copies takes them in turn, by itself |
| F7V-RUN-06 | OperaSoft's check: sector 7's bytes are at 512h of sector 8 (SAM) |
| F7V-RUN-07 | the passes of the eight regions read last are kept (our choice) |
| F7V-RUN-08 | nine sectors with copies read in turn: each gives both, from a saved state the same, from a new disk again |
| F7V-RUN-09 | sixteen sectors with copies read in turn: the same |
| F7V-RUN-10 | one-sided disk: heads 0 and 1 take the copies in turn together |
| F7V-RUN-11 | FORMAT over a sector with stored gap bytes: saved and read back, all nine sectors whole |
| F7V-RUN-12 | the same with Offset-Info: its positions are used again |
| F7V-RUN-13 | FM: formatted, written, saved and read back, all nine sectors |
| F7V-RUN-14 | an FM image: a written sector is in the saved file |
| F7V-RUN-15 | the same for a sector with stored gap bytes |
| F7V-RUN-16 | stored gap bytes never make a length that reads as copies |
| F7V-RUN-17 | gap bytes across the index end where the first sector starts |
| F7V-RUN-18 | a sector left without a data mark is saved so, not as it was |
| F7V-HED-01 | head 1 reads side 0 of a one-sided disk, side 1 of a two-sided one |
| F7V-WPR-01 | a protected disk: ST3 40h; a write ends 40 02 and changes nothing |
| F7V-MIR-01 | units 2 and 3 wired as mirrors are the same drives |
| F7V-ST-01 | drive and controller saved in a data field and loaded: the same continuation |
| F7V-TIM-01 | nine sectors in ID order are read within one turn |
| F7V-WPR-02 | a write to a protected disk through the bus changes nothing |
| F7V-CLK-01 | at the end of the Clock no sum wraps, and the drive state loads |
| F7V-ST-02 | random sessions continue the same through save and load of every part |
| F7V-ST-03 | a drive state with an impossible pass record is refused |
| F7V-README-01 | the README's program reads back the sector it wrote |

## The interface in the emulator (`plus3_floppy_test`)

| ID | What it checks |
|---|---|
| K3F-BUS-01 | issue 5, attached, NR 81=08 and 80=80: IN 2FFD is the main status 80 |
| K3F-BUS-02 | NR 81 bit 3 clear: IN 2FFD is FF (zxnext.vhd:1694) |
| K3F-BUS-03 | bus off: IN 2FFD is FF and no byte reaches the controller (top5:2152) |
| K3F-BUS-04 | NR 80 bit 5: IN 3FFD is FF and the waiting byte is consumed (:1872) |
| K3F-BUS-05 | issues 2 and 4 have no floppy signals (zxnext.vhd:1681): no interface, FF |
| K3F-BUS-06 | decoded by A15:12 and A1:0 only: 2001 and 2FF1 status, 3F01 data, 2FFF not |
| K3F-BUS-07 | OUT 2FFD is no write strobe (zxnext.vhd:1695) |
| K3F-BUS-08 | OUT 3FF9 is Soundrive's while its mode 2 decode is on (:2708), else strobes |
| K3F-BUS-09 | I/O trap on too: the controller's byte, and the trap's cause 01 (:3835) |
| K3F-BUS-10 | not attached, every bit on: FF |
| K3F-MOT-01 | OUT 1FFD bit 3 sets and clears the motor, only with NR 81 bit 3 (:3751) |
| K3F-MOT-02 | the latch takes bit 3 with paging locked and with NR 82 bit 3 clear (:3757) |
| K3F-MOT-03 | NR 81 bit 3 off clears the latch, and it stays off when set again (:3751) |
| K3F-MOT-04 | bus off stops the drive motor; the latch is kept (top5:2152) |
| K3F-MOT-05 | a soft reset clears the latch (zxnext.vhd:3748) |
| K3F-MOT-06 | the MF+3 readback of 1FFD shows the motor latch (zxnext.vhd:4312) |
| K3F-RST-01 | a soft reset resets the controller when the bus is on before or after it |
| K3F-RST-02 | NR 02 bit 7 holds the controller in reset while it is 1 (top5:882) |
| K3F-RST-03 | after a hard init the disk is still in and reads (the clock was rebased) |
| K3F-SPD-01 | NR 07=3 then bus on: 3.5 MHz, and NR 07 keeps 3 |
| K3F-SPD-02 | bus off: 28 MHz again; a soft reset that turns the bus on gives 3.5 MHz |
| K3F-SPD-03 | NR 07 written while the bus is on is stored, and used when it goes off |
| K3F-SPD-04 | a state saved with the bus on loads at 3.5 MHz, contention included |
| K3F-SPD-05 | NR 80 bit 7 changes the speed the contention model sees too |
| K3F-TIM-01 | a read gives a byte every 896 master cycles (250 kbit/s) at 50 and 60 Hz |
| K3F-TIM-02 | a Z80 loop reads a whole sector: 512 bytes, result 40 80 00 |
| K3F-TIM-03 | IN reads the status of the I/O cycle: RQM rising 40 cycles into it is seen, 100 is not |
| K3F-STA-01 | a state restored in the middle of a sector reads on as the unbroken run |
| K3F-STA-02 | the stream grows only with the interface attached, a disk in or not |
| K3F-STA-03 | issues 2 and 4 carry no floppy block; the latch comes back after a restore |
| K3F-STA-04 | .jns with an unmodified disk: its path and hash, no contents, and it is back |
| K3F-STA-05 | .jns with a changed disk: the changed contents come back, the file is untouched |
| K3F-STA-06 | a disk file that is missing or different, or a board 2 machine: a warning |
| K3F-STA-07 | a cut fdc state or a spoiled disk member: it loads with a warning |
| K3F-STA-08 | inserting and ejecting a disk empties the rewind ring |
| K3F-FIL-01 | written sectors, exit without saving: the file is unchanged, one warning |
| K3F-FIL-02 | Save writes the sector where the DSK layout puts it; save on exit writes too |
| K3F-FIL-03 | no temporary file can be made: an error, and the old file is whole |
| K3F-FIL-04 | a write protected disk: ST3 bit 6, and it does not change |
| K3F-FIL-05 | one file in one drive only, by its name and by a symbolic link to it |
| K3F-FIL-06 | a UTF-8 name with spaces loads; a directory, an empty and a huge file do not |
| K3F-FIL-07 | a disk from a .zip goes in; Save is refused; Save As works |
| K3F-FIL-08 | Save puts a new file in place of the old one, which is never rewritten |
| K3F-FIL-09 | a file changed since it was read is not written: Save and exit fail, it is whole |
| K3F-FIL-10 | a file that has gone is written again, and a second Save after a Save works |
| K3F-FIL-11 | --load x.dsk honours the write protection asked for drive A |
| K3F-FIL-12 | a read-only file is not replaced |
| K3F-FIL-13 | Save through a symbolic link writes the file and keeps the link |
| K3F-FIL-14 | Save keeps the file's permissions |
| K3F-FIL-15 | Save As onto the other drive's file is refused |
| K3F-FIL-16 | a disk that no longer fits DSK is written as extended DSK, and the log says so |
| K3F-LIF-01 | an interface a .jns attached stays over a cold boot, its changed disk and all |
| K3F-LIF-02 | released (Preferences detaches), a cold boot drops it and logs the changed disk |
| K3F-LIF-03 | a rewind-stream state without the interface: the drive still answers |
| K3F-LIF-04 | a .jns without floppy state loaded in place: the drive still answers |
| K3F-LIF-05 | a changed disk replaced by a load, or ejected, is logged once each time |
| K3F-LIF-06 | .jns carries the disk in drive B and drive A's write protection |
| K3F-REP-01 | the report names the disk, its hash, geometry and state, never its contents |
| K3F-CNV-01 | +3 with the interface attached powers on with NR 81=08 and 80=88 (GH #657) |
| K3F-CNV-02 | a Next with it, and a +3 without it, are left as the hardware powers on |
| K3F-CNV-03 | on a Next a program turns the bus on itself and the controller answers |
| K3F-CNV-04 | a +3 with it, asked for 28 MHz, powers on at 3.5 MHz (the bus is on) |
| K3F-PRO-01 | a weak sector varies, and reads the same after a restored state and a .jns |
| K3F-PRO-02 | a protected disk written and saved keeps its error sector, and it is weak again |

## The GUI (`floppy_menu_test`)

| ID | What it checks |
|---|---|
| K3G-01 | File > Floppy Drives: all off when detached; attached, Insert is on, Eject needs a disk |
| K3G-02 | insert, write protect and eject reach the interface, with no question asked |
| K3G-03 | a changed disk at eject, replace and quit asks; Cancel keeps it, Save writes it |
| K3G-04 | Preferences: the fields round trip, off unless Issue 5; Apply attaches by a restart |
| K3G-05 | an opened .dsk: refused without the interface, into A on a Next, a cold boot on a +3 |
| K3G-06 | loading a .jns asks about a changed disk; Cancel loads nothing |
| K3G-07 | opening a .dsk asks about a changed disk in drive A; Cancel keeps it |
| K3G-08 | a declined restart leaves the interface attached, and asks nothing about disks |
| K3G-09 | detaching asks about a changed disk; Cancel declines, Discard releases and restarts |
| K3G-10 | write on close: a disk that cannot be written is asked about before the window goes |
| K3G-11 | Save over a file another program changed asks: Cancel leaves it, Overwrite writes |
| K3G-12 | close: Discard at A then Cancel at B keeps the window and A's changed disk |
| K3G-13 | close: Save in the question after a failed write opens Save As, and writes there |
