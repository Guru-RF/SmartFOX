#include "storagefree.h"
#include <FatFS.h>
#include <diskio.h>
#include <memory>
#include <vector>

// A computer that deletes or replaces a file does not say which sectors that
// leaves free, and the flash layer (lib/FatFS/lib/SPIFTL) goes on keeping what
// was in them. Once every sector has been written at some time, the drive is
// full for that layer, however little there is on it: for each write it then
// has to move other sectors about. A save can take more than a minute, and a
// power cut during one costs files. So the fox says at every start what is free.
//
// No file system is written for this. The flash layer takes the sectors out of
// its map of the drive, and that map goes to the flash as after any write.
//
// It has to come before anything is written. A write to a drive that is still
// full moves files about, with the risk above; and a block that the flash layer
// is still filling must not become empty under it.
void storageHandBackFree() {
  fatfs::DWORD clusters = 0;
  fatfs::FATFS *v = nullptr;
  if (fatfs::f_getfree("", &clusters, &v) != fatfs::FR_OK)
    return;
  if (v->fs_type != FS_FAT12) // 12 bits per cluster: always so on a drive this small
    return;
  const uint32_t end = v->n_fatent; // the clusters are 2 ... end - 1
  std::vector<uint8_t> fat(((end * 3 + 1) / 2 + 511) / 512 * 512);
  if (fatfs::disk_read(v->pdrv, fat.data(), v->fatbase, fat.size() / 512) != fatfs::RES_OK)
    return;
  // 0: free. Another cluster: the next one of the file. 'end' or more: its last.
  const auto entry = [&](uint32_t cluster) {
    const size_t at = cluster * 3 / 2;
    const uint32_t two = (uint32_t)fat[at] | (uint32_t)fat[at + 1] << 8;
    return cluster & 1 ? two >> 4 : two & 0xFFF;
  };
  if (entry(0) < 0xF00) // how every FAT begins: this is not one
    return;

  enum : uint8_t { KEEP = 1, REACHED = 2, FOLDER = 4, LOOKED = 8 };
  std::vector<uint8_t> is(end);
  for (uint32_t c = 2; c < end; c++)
    is[c] = entry(c) ? KEEP : 0;

  // A computer that was unplugged too soon can leave a file, an edited
  // config.txt above all, whose clusters the FAT still calls free. What the fox
  // can read of it now it must be able to read afterwards: whatever a file or a
  // folder leads to stays. (Each cluster is followed once and looked through
  // once, so that this ends whatever is on the drive.)
  std::vector<uint8_t> sector(512);
  const auto look = [&](fatfs::LBA_t at) { // false: the folder ends here
    if (fatfs::disk_read(v->pdrv, sector.data(), at, 1) != fatfs::RES_OK)
      return false;
    for (const uint8_t *e = sector.data(); e < sector.data() + 512; e += 32) {
      if (e[0] == 0)
        return false;
      if (e[0] == 0xE5 || e[0] == '.') // deleted; the folder itself and the one above it
        continue;
      // The first cluster. (0: an empty file, the label, a piece of a long name.)
      uint32_t c = (uint32_t)e[26] | (uint32_t)e[27] << 8;
      if (c >= 2 && c < end && (e[11] & AM_DIR))
        is[c] |= FOLDER;
      for (; c >= 2 && c < end && !(is[c] & REACHED); c = entry(c))
        is[c] |= KEEP | REACHED;
    }
    return true;
  };
  for (uint32_t i = 0; i < v->n_rootdir / 16u; i++)
    if (!look(v->dirbase + i))
      break;
  for (bool again = true; again;) {
    again = false;
    for (uint32_t first = 2; first < end; first++) {
      if ((is[first] & (FOLDER | LOOKED)) != FOLDER)
        continue;
      again = true; // it may lead to folders before it
      bool more = true;
      for (uint32_t c = first; more && c >= 2 && c < end && !(is[c] & LOOKED); c = entry(c)) {
        is[c] |= LOOKED;
        for (uint32_t i = 0; more && i < v->csize; i++)
          more = look(v->database + (c - 2) * v->csize + i);
      }
    }
  }

  for (uint32_t c = 2; c < end; c++) {
    if (is[c] & KEEP)
      continue;
    const uint32_t first = c;
    while (c < end && !(is[c] & KEEP))
      c++;
    // The first and the last free sector, as FatFs says it after deleting a
    // file. (The core leaves out the last one. Naming the sector after it
    // instead would lose a file on the day the core takes it as FatFs means it.)
    fatfs::LBA_t range[2] = {v->database + (first - 2) * v->csize, v->database + (c - 2) * v->csize - 1};
    fatfs::disk_ioctl(v->pdrv, CTRL_TRIM, range);
  }
}

// Which of two names for one file goes: the higher one. 0: it stays.
static int spareName(const fatfs::FILINFO &f) {
  const String n = f.fname;
  if (!f.altname[0] && n.indexOf('~') > 0)
    return 4; // its long name is gone already, "MY_SON~1.MOD" is what is left
  if (n.endsWith(".new") || n.endsWith(".tmp"))
    return 3;
  return n.endsWith(".old") ? 2 : n.endsWith(".bak") ? 1 : 0;
}

// FatFs renames a file by writing the new name, and then taking the old one
// away. If the two are in different sectors of the folder, the flash layer can
// write its map in between (it does when it has to make room), and if the power
// fails after that, the file has both names. To delete one of them, as the start
// does with "config.new", would take the data from under the other: the
// settings, a song, a saved payload. So the spare name goes first, and alone.
void storageEndRenames(const char *folder) {
  struct Name {
    uint32_t cluster, size;
    int spare;
    String path;
  };
  std::vector<Name> names;
  std::unique_ptr<fatfs::FIL> f(new fatfs::FIL); // (4 KB, too much for the stack)
  fatfs::FILINFO i;
  fatfs::DIR d;
  if (fatfs::f_opendir(&d, folder) != fatfs::FR_OK)
    return;
  while (fatfs::f_readdir(&d, &i) == fatfs::FR_OK && i.fname[0]) {
    const String path = String(folder) + "/" + i.fname;
    if ((i.fattrib & AM_DIR) || !i.fsize || fatfs::f_open(f.get(), path.c_str(), FA_READ) != fatfs::FR_OK)
      continue;
    names.push_back({(uint32_t)f->obj.sclust, (uint32_t)i.fsize, spareName(i), path});
    fatfs::f_close(f.get());
  }
  fatfs::f_closedir(&d);
  for (size_t a = 0; a < names.size(); a++)
    for (size_t b = a + 1; b < names.size(); b++) {
      if (names[a].cluster != names[b].cluster || names[a].size != names[b].size)
        continue;
      const Name &spare = names[a].spare > names[b].spare ? names[a] : names[b];
      const char *path = spare.path.c_str();
      if (!spare.spare)
        continue;
      // First the name gets no data. That is one sector: it is done, or it is
      // not. Then deleting it frees nothing.
      fatfs::UINT none;
      fatfs::f_chmod(path, 0, AM_RDO);
      if (fatfs::f_open(f.get(), path, FA_WRITE) != fatfs::FR_OK)
        continue;
      f->obj.sclust = 0;
      f->obj.objsize = 0;
      fatfs::f_write(f.get(), "", 0, &none); // (so that f_close() writes the above to the folder)
      if (fatfs::f_close(f.get()) == fatfs::FR_OK && fatfs::f_stat(path, &i) == fatfs::FR_OK && !i.fsize && fatfs::f_unlink(path) == fatfs::FR_OK)
        Serial.println("[drive] " + spare.path + ": a second name for the same file, taken away");
    }
}
