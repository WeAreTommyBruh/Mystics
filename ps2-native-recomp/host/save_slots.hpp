#pragma once
// Legaia 2: Duel Saga saves as plain files beside the memory card (docs/SAVE_FORMAT.md in the Mystics repository).
//
// The game keeps using its memory card image (userdata/saves/legaia2.ps2): nothing changes for its own save and load menus. Beside
// the card, in "<card name>-slots/", each of the game's 12 save slots is also a plain file, slot_01.sav to slot_12.sav, the
// game's lega2save00..11 byte for byte, which a hex editor or a save editor can open. Two moments keep them in step:
//   - when the program starts (before the game reads the card): a slot file that was changed since Mystics last wrote it is put
//     into the card, its checksum table repaired if the edit broke it (with a warning in the log), the card file copied to its
//     backups folder first;
//   - each time the card file is written after the game saved: every slot that changed on the card is written to its slot file.
// A slot file that holds something Mystics did not write itself is copied to "<file>.<date>_<time>.bak" before it is replaced.
// PS2_SAVE_SLOTS=0 switches it all off.
#include <cstddef>
#include <string>

namespace mystics::save_slots {

// The card's folder for this disc ("BASLUS-20414" for SLUS-20414, "BESLES-50891" for SLES-50891), or "" for any other disc.
std::string folder_for_serial(const std::string &serial);

// "<folder of the card>/<card name without extension>-slots"
std::string slots_dir(const std::string &card);

// Brings edited slot files into the card file. Call before the game starts (the card file is not held yet).
void sync_at_start(const std::string &card, const std::string &folder);

// Writes the slots that changed on the card file to their slot files. Call after the card file was written.
void sync_after_save(const std::string &card, const std::string &folder);

// The game's checksum of a 16276-byte slot: true when it was right; `data` gets the right table either way.
bool repair_checksum(unsigned char *data, std::size_t size);

}  // namespace mystics::save_slots
