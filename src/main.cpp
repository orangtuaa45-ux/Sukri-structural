// BE-Structural — Litematica-style schematic mod for Minecraft Bedrock
// Author: King_sukri
// Based on the open-source BE-Matica project

#include "easyplace.hpp"
#include "hologram.hpp"
#include "textured.hpp"
#include "library.hpp"
#include "litematic.hpp"
#include "materials_panel.hpp"
#include "waila.hpp"

#include <pl/Input.hpp>
#include <pl/Mod.hpp>
#include <pl/ModMenu.hpp>
#include <pl/ModMenuConfig.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

namespace bestructural {

namespace fs = std::filesystem;
namespace mm = pl::modmenu;

constexpr const char *kModule = "bestructural.main";
// Its own module so the control panel can be switched on and off in the launcher.
constexpr const char *kControlsModule = "bestructural.controls";
constexpr const char *kLookModule = "bestructural.lookat";

// The launcher app can always read its own folder on shared storage; Download needs "All files access".
fs::path appStorageDir() {
  std::string pkg;
  std::getline(std::ifstream("/proc/self/cmdline"), pkg, '\0');
  pkg = pkg.substr(0, pkg.find(':'));
  return fs::path("/sdcard/Android/data") / pkg / "files";
}

std::string sizeText(const Structure &s) {
  return std::to_string(s.size[0]) + " x " + std::to_string(s.size[1]) + " x " + std::to_string(s.size[2]);
}

class Mod {
public:
  static Mod &instance() {
    static Mod mod;
    return mod;
  }

  bool load(pl::mod::ModContext &ctx) {
    ctx.logger().info("BE-Structural {} loaded (built {} {})", ctx.info().version, __DATE__, __TIME__);
    return true;
  }

  bool enable(pl::mod::ModContext &ctx) {
    ctx_ = &ctx;
    structuresDir_ = appStorageDir() / "BE-Structural" / "structures";
    std::error_code ec;
    fs::create_directories(structuresDir_, ec);

    bool ok = mm::ModuleBuilder(kModule, "BE-Structural")
                  .description("Load a structure and see the blocks it needs.")
                  .modId(ctx.id())
                  .defaultEnabled(true)
                  .hideInHudEditor(false)
                  .onToggle([this](std::string_view, bool on) {
                    std::lock_guard lock(mu_);
                    enabled_ = on;
                    hologram::setVisible(enabled_ && hologramOn_);
                    applyLookLocked();
                    syncPanelLocked();
                  })
                  .onConfigChanged([this](std::string_view, std::string_view key, std::string_view value) {
                    onSetting(key, value);
                  })
                  .registerModule();
    if (!ok) ctx.logger().warn("BE-Structural: menu registration failed");
    ok = mm::ModuleBuilder(kControlsModule, "BE-Structural Controls")
             .description("Floating control panel: move, rotate, layer controls and the block list.")
             .modId(ctx.id())
             .defaultEnabled(true)
             .hideInHudEditor(false)
             .onToggle([this](std::string_view, bool on) {
               std::lock_guard lock(mu_);
               controls_ = on;
               syncPanelLocked();
             })
             .registerModule();
    if (!ok) ctx.logger().warn("BE-Structural: controls module registration failed");
    ok = mm::ModuleBuilder(kLookModule, "BE-Structural Look-at")
             .description("Card naming the block under the crosshair.")
             .modId(ctx.id())
             .defaultEnabled(true)
             .hideInHudEditor(true)
             .registerModule();
    if (!ok) ctx.logger().warn("BE-Structural: look-at module registration failed");
    waila_.init(kLookModule);
    panel_.init(kControlsModule, ctx.id(), [this](std::string_view key, std::string_view value) { onSetting(key, value); });
    hologram::setProgressListener([this](size_t built, size_t total) {
      panel_.setProgress(built, total);
      std::lock_guard lock(mu_);
      autoLockLocked(built, total);
    });
    const auto surface = mm::getHudSurfaceSize();
    ctx.logger().info("BE-Structural: HUD surface {}x{}", surface.width, surface.height);

    loadSettings();
    hologram::setOpacity(opacity_ / 100.0f);
    hologram::setOutlines(outlinesOn_);
    hologram::setFill(fillOn_);
    hologram::setVisible(hologramOn_);
    textured::setCacheDir(structuresDir_.parent_path() / "texture_cache");
    textured::setEnabled(texturedOn_);
    applyLookLocked();
    easyplace::setEnabled(easyPlaceOn_);
    hologram::setOriginListener([this](std::array<int, 3> origin) {
      std::lock_guard lock(mu_);
      origin_ = origin, haveOrigin_ = true;
      saveSettingsLocked();
      // Keeps the Location fields current, except right after one was typed (that would reset the field).
      if (!originTyped_) publishLocked();
      originTyped_ = false;
    });
    {
      // The structure comes back where it was left, with the same rotation, mirror and layer view.
      std::lock_guard lock(mu_);
      if (rememberOn_ && !savedName_.empty() && haveOrigin_) {
        const auto origin = origin_;
        loadLocked(savedName_, &savedView_, &origin);
      }
    }
    easyplace::setAirPlace(airPlaceOn_);
    easyplace::setAutoSelect(autoSelectOn_);
    {
      std::lock_guard lock(mu_);
      syncPanelLocked();
    }
    easyplace::installAsync(
        ctx.logger(), [this](const std::string &text) { panel_.toast(text); },
        [this] {
          // Runs on the game thread right after a placement; the settings page is updated from here too.
          std::lock_guard lock(mu_);
          if (loadedName_.empty() || view_.layers != View::Layers::Single) return;
          if (view_.layer + 1 >= loaded_.size[1]) {
            panel_.toast("Structure complete!");
            return;
          }
          ++view_.layer;
          hologram::setView(view_);
          saveSettingsLocked();
          panel_.toast("Layer " + std::to_string(view_.layer) + " done, now layer " + std::to_string(view_.layer + 1));
          publishLocked();
        },
        [this](bool ok, const std::string &error) {
          std::lock_guard lock(mu_);
          easyPlaceOk_ = ok;
          if (!ok) {
            status_ = "Easy Place unavailable: " + error;
            ctx_->logger().warn("BE-Structural: {}", status_);
          }
          publishLocked();
        });
    hologram::installAsync(ctx.logger(), [this](bool ok, const std::string &error) {
      std::lock_guard lock(mu_);
      hologramOk_ = ok;
      if (!ok) {
        status_ = "Hologram unavailable: " + error;
        ctx_->logger().warn("BE-Structural: {}", status_);
      }
      publishLocked();
    });

    std::lock_guard lock(mu_);
    scanLocked();
    publishLocked();
    ctx.logger().info("BE-Structural enabled, structures folder: {}", structuresDir_.string());
    return true;
  }

  bool disable(pl::mod::ModContext &ctx) {
    hologram::setProgressListener(nullptr);
    hologram::setOriginListener(nullptr);
    hologram::setLookListener(nullptr);
    waila_.update({});
    panel_.shutdown();
    hologram::uninstall();
    easyplace::uninstall();
    mm::clearConfigSchema(kModule);
    mm::unregisterModule(kModule);
    mm::unregisterModule(kControlsModule);
    mm::unregisterModule(kLookModule);
    ctx.logger().info("BE-Structural disabled");
    return true;
  }

private:
  void onSetting(std::string_view key, std::string_view value) {
    if (key == "import") return importFile();
    std::lock_guard lock(mu_);
    if (publishing_) return;  // the launcher echoing values from the page we are setting
    if (key == "file") {
      loadLocked(std::string(value));
    } else if (key == "refresh") {
      scanLocked();
      status_ = files_.empty() ? "No structures yet" : std::to_string(files_.size()) + " structures found";
    } else if (key == "textured") {
      texturedOn_ = value == "true" || value == "1";
      textured::setEnabled(texturedOn_);
      saveSettingsLocked();
    } else if (key == "hologram") {
      hologramOn_ = value == "true" || value == "1";
      hologram::setVisible(enabled_ && hologramOn_);
      saveSettingsLocked();
    } else if (key == "easyplace") {
      easyPlaceOn_ = value == "true" || value == "1";
      easyplace::setEnabled(easyPlaceOn_);
      saveSettingsLocked();
      syncLayerLocked();
      return;
    } else if (key == "autoselect") {
      autoSelectOn_ = value == "true" || value == "1";
      easyplace::setAutoSelect(autoSelectOn_);
      saveSettingsLocked();
      return;
    } else if (key == "airplace") {
      airPlaceOn_ = value == "true" || value == "1";
      easyplace::setAirPlace(airPlaceOn_);
      saveSettingsLocked();
      return;
    } else if (key == "lock") {
      locked_ = value == "true" || value == "1";
      saveSettingsLocked();
      panel_.toast(locked_ ? "Placement locked" : "Placement unlocked");
    } else if (key == "autolock" || key == "remember") {
      (key == "autolock" ? autoLockOn_ : rememberOn_) = value == "true" || value == "1";
      saveSettingsLocked();
    } else if (key == "autolock_pct") {
      autoLockPct_ = std::clamp(std::atoi(std::string(value).c_str()), 1, 100);
      saveSettingsLocked();
      return;  // no page change needed while the slider is dragged
    } else if (key == "origin_x" || key == "origin_y" || key == "origin_z") {
      // Typed coordinates apply once they are a whole number; half-typed text ("-") is ignored.
      const std::string text(value);
      char *end = nullptr;
      const long v = std::strtol(text.c_str(), &end, 10);
      if (text.empty() || *end || locked_) {
        if (locked_) panel_.toast("Placement is locked");
        return;
      }
      origin_[key.back() - 'x'] = static_cast<int>(v);
      originTyped_ = true;
      hologram::setOrigin(origin_);
      return;
    } else if (key == "move") {
      if (locked_) return panel_.toast("Placement is locked");
      hologram::moveToPlayer();
      status_ = "Hologram moved to you";
    } else if (onPlacementLocked(key, value)) {
      return;  // hologram-only change; the page stays as it is
    } else if (key == "lookat") {
      lookOn_ = value == "true" || value == "1";
      applyLookLocked();
      saveSettingsLocked();
    } else if (key == "outlines" || key == "fill") {
      const bool on = value == "true" || value == "1";
      (key == "outlines" ? outlinesOn_ : fillOn_) = on;
      hologram::setOutlines(outlinesOn_);
      hologram::setFill(fillOn_);
      saveSettingsLocked();
    } else if (key == "opacity") {
      opacity_ = std::clamp(std::atoi(std::string(value).c_str()), 10, 100);
      hologram::setOpacity(opacity_ / 100.0f);
      saveSettingsLocked();
      return;  // no page change needed while the slider is dragged
    } else if (key == "autoplace") {
      autoPlaceOn_ = value == "true" || value == "1";
      easyplace::setAutoPlace(autoPlaceOn_);
      saveSettingsLocked();
      return;
    } else if (key == "autoplace_speed") {
      autoPlaceSpeed_ = std::clamp(std::atoi(std::string(value).c_str()), 1, 64);
      easyplace::setAutoPlaceSpeed(autoPlaceSpeed_);
      saveSettingsLocked();
      return;
    } else {
      return;
    }
    publishLocked();
  }

  // Nudge, rotate, mirror and layer controls. Returns false if `key` isn't one of them.
  bool onPlacementLocked(std::string_view key, std::string_view value) {
    static constexpr struct {
      const char *key;
      int dx, dy, dz;
    } kNudges[] = {{"up", 0, 1, 0}, {"down", 0, -1, 0}};
    // The D-pad follows the player's view: x is to the right, z is forward.
    static constexpr struct {
      const char *key;
      int right, forward;
    } kViewNudges[] = {{"forward", 0, 1}, {"back", 0, -1}, {"left", -1, 0}, {"right", 1, 0}};
    const bool moves = key == "rotate" || key == "mirror" ||
                       std::any_of(std::begin(kNudges), std::end(kNudges), [&](const auto &n) { return key == n.key; }) ||
                       std::any_of(std::begin(kViewNudges), std::end(kViewNudges), [&](const auto &n) { return key == n.key; });
    if (moves && locked_) {
      panel_.toast("Placement is locked");
      return true;
    }
    for (const auto &n : kNudges)
      if (key == n.key) {
        hologram::nudge(n.dx, n.dy, n.dz);
        return true;
      }
    for (const auto &n : kViewNudges)
      if (key == n.key) {
        hologram::nudgeView(n.forward, n.right);
        return true;
      }
    const int maxLayer = loadedName_.empty() ? 0 : loaded_.size[1] - 1;
    if (key == "rotate") {
      view_.rotation = (view_.rotation + 1) % 4;
    } else if (key == "mirror") {
      view_.mirror = !view_.mirror;
    } else if (key == "layers") {
      view_.layers = value == "single" ? View::Layers::Single
                     : value == "upto" ? View::Layers::UpTo
                                       : View::Layers::All;
    } else if (key == "layer") {
      view_.layer = std::clamp(std::atoi(std::string(value).c_str()) - 1, 0, maxLayer);
    } else if (key == "layer_up" || key == "layer_down") {
      view_.layer = std::clamp(view_.layer + (key == "layer_up" ? 1 : -1), 0, maxLayer);
      if (view_.layers == View::Layers::All) view_.layers = View::Layers::Single;
      hologram::setView(view_);
      saveSettingsLocked();
      publishLocked();  // keeps the layer slider in step with the buttons
      return true;
    } else {
      return false;
    }
    hologram::setView(view_);
    saveSettingsLocked();
    syncLayerLocked();
    return true;
  }

  // Locks placement once the build passes the auto-lock percentage. Only on the way up past it, so a structure
  // that comes back already past it, or one unlocked by hand, stays as the user left it.
  void autoLockLocked(size_t built, size_t total) {
    if (total == 0) return;
    const int pct = static_cast<int>(built * 100 / total), last = lastPct_;
    lastPct_ = pct;
    if (!autoLockOn_ || locked_ || last < 0 || last >= autoLockPct_ || pct < autoLockPct_) return;
    locked_ = true;
    saveSettingsLocked();
    panel_.toast("Placement locked at " + std::to_string(pct) + "% built");
    publishLocked();
  }

  void addSettingsNodesLocked(mm::ConfigSchemaBuilder &schema) {
    using N = mm::ConfigNodeV2;
    using T = mm::ConfigControlTypeV2;
    auto flag = [](bool on) { return on ? "true" : "false"; };
    schema.node(N{.id = "lock", .key = "lock", .category = "settings",
                  .title = "Kunci posisi hologram / Lock hologram position",
                  .description = "Blokir semua perpindahan, rotasi, dan mirror. Sama dengan ikon gembok di panel.\n"
                                 "Blocks all moving, rotating, and mirroring. Same as the lock icon on the panel.",
                  .section = "Posisi / Position", .type = T::Toggle, .defaultValue = "false",
                  .currentValue = flag(locked_), .hasCurrentValue = true});
    schema.node(N{.id = "autolock", .key = "autolock", .category = "settings",
                  .title = "Kunci otomatis / Auto-lock",
                  .description = "Posisi dikunci sendiri setelah sekian persen struktur selesai dibangun.\n"
                                 "Position locks itself once this much of the structure is built.",
                  .section = "Posisi / Position", .type = T::Toggle, .defaultValue = "true",
                  .currentValue = flag(autoLockOn_), .hasCurrentValue = true});
    schema.node(N{.id = "autolock_pct", .key = "autolock_pct", .category = "settings",
                  .title = "Kunci otomatis setelah / Auto-lock after",
                  .section = "Posisi / Position", .type = T::SliderInt, .defaultValue = "10",
                  .currentValue = std::to_string(autoLockPct_), .hasCurrentValue = true,
                  .minValue = "1", .maxValue = "100", .step = "1", .unit = "%",
                  .visibleWhen = {{.key = "autolock", .op = mm::ConfigConditionOpV2::Truthy}}});
    schema.node(N{.id = "remember", .key = "remember", .category = "settings",
                  .title = "Ingat posisi terakhir / Remember last position",
                  .description = "Posisi dan struktur dikembalikan saat game restart atau masuk world lagi.\n"
                                 "Position and structure are restored after a game restart or re-entering the world.",
                  .section = "Posisi / Position", .type = T::Toggle, .defaultValue = "true",
                  .currentValue = flag(rememberOn_), .hasCurrentValue = true});
    schema.node(N{.id = "lookat", .key = "lookat", .category = "settings",
                  .title = "Info blok yang dilihat / Block-you're-looking-at info",
                  .description = "Tampilkan nama blok di bawah crosshair, dan blok apa yang struktur butuhkan di sana.\n"
                                 "Shows the block under the crosshair, and what the structure wants there instead.",
                  .type = T::Toggle, .defaultValue = "true",
                  .currentValue = flag(lookOn_), .hasCurrentValue = true});
    if (loadedName_.empty()) return;
    static constexpr const char *kAxes[][2] = {{"origin_x", "X"}, {"origin_y", "Y"}, {"origin_z", "Z"}};
    for (int k = 0; k < 3; ++k)
      schema.node(N{.id = kAxes[k][0], .key = kAxes[k][0], .category = "settings",
                    .title = kAxes[k][1],
                    .description = k == 0 ? "Koordinat dunia pojok struktur. Ketik angka untuk pindahkan langsung.\n"
                                            "World coordinate of the structure's corner. Type a number to jump there."
                                          : "",
                    .section = "Koordinat / Coordinates", .type = T::Text,
                    .currentValue = std::to_string(origin_[k]),
                    .hasCurrentValue = true, .placeholder = "0", .maxLength = 9, .disabled = locked_});
  }

  void addHelpNodes(mm::ConfigSchemaBuilder &schema) {
    using N = mm::ConfigNodeV2;
    static constexpr const char *kTopics[][2] = {
        {"Cara mulai / Getting started",
         "1. Di tab Structural, ketuk Muat Struktur dan pilih file .mcstructure (atau .litematic dari Java).\n"
         "2. Pilih struktur dari dropdown — hologram langsung muncul di posisi kamu berdiri.\n"
         "3. Bangun di dalam blok hologram biru. Blok yang sudah dipasang hilang dari hologram.\n\n"
         "1. In the Structural tab, tap Load Structure and pick a .mcstructure file (or a Java .litematic).\n"
         "2. Pick a structure from the dropdown — the hologram appears right where you're standing.\n"
         "3. Build inside the blue hologram blocks. Placed blocks disappear from the hologram."},
        {"Panel kontrol / Control panel",
         "Panel mengambang aktif selama modul BE-Structural Controls dihidupkan. Seret headernya untuk pindah "
         "posisi; panah lipat untuk menyembunyikan. Header menampilkan persentase struktur yang sudah selesai.\n"
         "Tab Pindah: D-pad geser hologram satu blok sesuai arah pandangan, tombol atas/bawah untuk naik turun, "
         "Rotate +90° putar, Mirror balik, < dan > pilih layer, Semua untuk tampilkan semua layer.\n\n"
         "The floating panel stays on while the BE-Structural Controls module is on. Drag its header to move "
         "it; the fold arrow hides it. The header shows how much of the structure is done.\n"
         "Move tab: the D-pad shifts the hologram one block in your look direction, up/down buttons change "
         "height, Rotate +90° turns it, Mirror flips it, < and > pick a layer, All shows every layer."},
        {"Kunci dan simpan posisi / Lock and save position",
         "Posisi, rotasi, mirror, dan layer tersimpan otomatis saat ada perubahan, dan kembali saat masuk game "
         "lagi. Ikon gembok di panel header mengunci posisi: semua perpindahan dan rotasi diblokir sampai "
         "dibuka lagi.\n\n"
         "Position, rotation, mirror, and layer save automatically on every change, and come back next time "
         "you open the game. The lock icon on the panel header locks the position: all moving and rotating "
         "is blocked until you unlock it again."},
        {"Easy Place",
         "Aktifkan di tab Easy Place. Pegang blok yang dibutuhkan, arahkan ke blok hologram-nya, lalu ketuk "
         "layar. Kalau blok yang dipegang salah, ada pesan di layar yang bilang blok mana yang dibutuhkan. "
         "Air dan lava: pakai ember dan arahkan ke tempat yang mau diisi.\n"
         "\u26A0\uFE0F Bisa dideteksi sebagai cheat di server orang lain.\n\n"
         "Turn it on in the Easy Place tab. Hold the block it wants, aim at its ghost spot, then tap the "
         "screen. If you're holding the wrong block, a message tells you which one it needs. Water and "
         "lava: use a bucket and aim at the spot to fill.\n"
         "\u26A0\uFE0F May be flagged as cheating on other people's servers."},
        {"Auto Place",
         "Aktifkan di tab Auto Place. Semua blok struktur dipasang otomatis secepat mungkin. Pastikan semua "
         "blok yang dibutuhkan sudah ada di inventory sebelum mengaktifkan.\n"
         "\u26A0\uFE0F Gunakan hanya di world sendiri atau server milik sendiri. Di server orang lain bisa kena ban.\n\n"
         "Turn it on in the Auto Place tab. Every block in the structure gets placed automatically, as fast "
         "as allowed. Make sure every block it needs is already in your inventory first.\n"
         "\u26A0\uFE0F Only use this on your own world or your own server. On someone else's server it can get you banned."},
        {"Tampilan hologram / Hologram appearance",
         "Tingkat transparan, Garis tepi blok, dan Warna isi bisa diubah di tab Structural. Nonaktifkan Show "
         "hologram untuk menyembunyikan tanpa menghapus struktur yang sudah dimuat.\n\n"
         "Opacity, Block outlines, and Fill color can all be changed in the Structural tab. Turn off Show "
         "hologram to hide it without unloading the structure."},
        {"Lokasi file / File location",
         "Struktur yang diimpor disimpan di Android/data/<launcher>/files/BE-Structural/structures. Setelah "
         "menambah file sendiri ke folder itu, ketuk Perbarui daftar file.\n\n"
         "Imported structures are stored at Android/data/<launcher>/files/BE-Structural/structures. After "
         "adding your own files to that folder, tap Refresh file list."},
    };
    for (size_t k = 0; k < std::size(kTopics); ++k)
      schema.node(N{.id = "help" + std::to_string(k), .category = "help",
                    .title = kTopics[k][0], .description = kTopics[k][1],
                    .type = mm::ConfigControlTypeV2::Info});
  }

 void syncLayerLocked() {
    panel_.setLayer(view_.layer, loadedName_.empty() ? 0 : loaded_.size[1], view_.layers != View::Layers::All);
    panel_.setState(hologramOn_, easyPlaceOn_, view_.mirror, locked_);
  }

  // Converts a Java Litematica schematic and keeps it as <name>.mcstructure next to the others.
  void importLitematicLocked(const std::string &path, const std::string &name) {
    std::ifstream in(path, std::ios::binary);
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Structure s;
    LitematicInfo info;
    std::string error;
    if (!loadLitematic(data, s, info, error)) {
      status_ = "Could not convert: " + error;
      return;
    }
    const std::string outName = fs::path(name).stem().string() + ".mcstructure";
    {
      const auto bytes = saveMcstructure(s);
      std::ofstream out(structuresDir_ / outName, std::ios::binary);
      if (!out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        status_ = "Could not save converted file";
        return;
      }
    }
    scanLocked();
    // Show the structure already in memory rather than reading back the file just written.
    showLocked(outName, std::move(s));
    status_ = "Converted " + name + " to " + outName;
    if (!info.unknownBlocks.empty())
      status_ += " (" + std::to_string(info.unknownBlocks.size()) + " Java block types have no Bedrock match and were left out)";
  }

  void importFile() {
    bool started = pl::input::openDocument("*/*", [this](const pl::input::DocumentResult &r) {
      std::lock_guard lock(mu_);
      if (!r.success) {
        if (!r.error.empty()) status_ = "Import failed: " + r.error;
      } else {
        // Only the name is kept, so a crafted display name can't write outside the folder.
        std::string name = fs::path(r.displayName.empty() ? r.path : r.displayName).filename().string();
        Structure probe;
        std::string error;
        if (fs::path(name).extension() == ".litematic") {
          importLitematicLocked(r.path, name);
        } else if (fs::path(name).extension() != ".mcstructure") {
          status_ = "Pick a .mcstructure or .litematic file";
        } else if (!loadStructureFile(r.path, probe, error)) {
          status_ = "Not a valid structure: " + error;
        } else {
          std::error_code ec;
          fs::copy_file(r.path, structuresDir_ / name, fs::copy_options::overwrite_existing, ec);
          if (ec) {
            status_ = "Could not save file: " + ec.message();
          } else {
            scanLocked();
            loadLocked(name);
          }
        }
      }
      if (!status_.empty()) ctx_->logger().info("BE-Structural import: {}", status_);
      publishLocked();
    });
    if (!started) {
      std::lock_guard lock(mu_);
      status_ = "File picker unavailable";
      publishLocked();
    }
  }

  void scanLocked() {
    files_.clear();
    for (const auto &p : findStructures({structuresDir_})) files_.push_back(p.filename().string());
  }

  // `view` and `origin` restore a saved placement; without them the structure appears at the player, or at the
  // current spot while placement is locked.
  void loadLocked(const std::string &name, const View *view = nullptr, const std::array<int, 3> *origin = nullptr) {
    Structure s;
    std::string error;
    if (!loadStructureFile(structuresDir_ / fs::path(name).filename(), s, error)) {
      status_ = "Failed to load " + name + ": " + error;
      ctx_->logger().warn("BE-Structural: {}", status_);
      return;
    }
    showLocked(name, std::move(s), view, origin);
  }

  void showLocked(const std::string &name, Structure &&s, const View *view = nullptr,
                  const std::array<int, 3> *origin = nullptr) {
    loaded_ = std::move(s);
    loadedName_ = name;
    materials_ = countMaterials(loaded_);
    status_ = "Loaded " + name;
    panel_.setContent(name.substr(0, name.rfind('.')), materials_);
    view_ = view ? *view : View{};
    lastPct_ = -1;
    hologram::setView(view_);
    const bool keep = origin || (locked_ && haveOrigin_);
    hologram::show(std::make_shared<const Structure>(loaded_), !keep);
    if (keep) hologram::setOrigin(origin ? *origin : origin_);
    saveSettingsLocked();
    syncLayerLocked();
    ctx_->logger().info("BE-Structural: loaded {} ({})", name, sizeText(loaded_));
  }

  // Rebuilds the settings page (the file list and material list change at runtime) and the overlay.
  void publishLocked() {
    syncLayerLocked();
    using N = mm::ConfigNodeV2;
    using T = mm::ConfigControlTypeV2;
    mm::ConfigSchemaBuilder schema;

    // === Tab struktur utama / Main structural tab ===
    schema.category("main", "Structural").defaultCategory("main");

    if (hologramOk_ && easyPlaceOk_)
      schema.category("autoplace", "Auto Place");

    if (hologramOk_ && easyPlaceOk_)
      schema.category("easyplace", "Easy Place");

    if (!loadedName_.empty() && hologramOk_)
      schema.category("place", "Pindah & Layer / Move & Layer");

    if (!loadedName_.empty())
      schema.category("materials", "Material");

    schema.category("settings", "Pengaturan / Settings");
    schema.category("help", "Panduan / Guide");

    // ── Structural tab ──────────────────────────────────────────
    schema.node(N{.id = "import", .key = "import", .category = "main",
                  .title = "Muat Struktur / Load Structure",
                  .description = "Pilih file .mcstructure atau .litematic dari penyimpanan kamu.\n"
                                 "Pick a .mcstructure or .litematic file from your storage.",
                  .type = T::Button});

    N file{.id = "file", .key = "file", .category = "main",
           .title = "Struktur aktif / Active structure", .type = T::Choice,
           .choiceStyle = mm::ConfigChoiceStyleV2::Dropdown,
           .currentValue = loadedName_, .hasCurrentValue = true};
    for (const auto &f : files_) file.options.push_back({.value = f, .label = f});
    if (files_.empty())
      file.description = "Belum ada struktur. Muat dulu lewat tombol di atas.\n"
                         "No structures yet. Load one with the button above first.";
    schema.node(std::move(file));

    if (hologramOk_) {
      schema.node(N{.id = "hologram", .key = "hologram", .category = "main",
                    .title = "Tampilkan hologram / Show hologram",
                    .type = T::Toggle, .defaultValue = "true",
                    .currentValue = hologramOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      schema.node(N{.id = "textured", .key = "textured", .category = "main",
                    .title = "Tekstur blok asli (eksperimental) / Real block textures (experimental)",
                    .description = "Blok di dekat kamu (sekitar 8 blok) tampil dengan model dan tekstur asli game. "
                                   "Matikan jika tampilan kacau.\n"
                                   "Blocks near you (about 8 blocks) use the game's own models and textures. "
                                   "Turn off if anything looks wrong.",
                    .type = T::Toggle, .defaultValue = "false",
                    .currentValue = texturedOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      schema.node(N{.id = "move", .key = "move", .category = "main",
                    .title = "Pindah hologram ke sini / Move hologram to me",
                    .description = "Sudut struktur diletakkan di posisi kamu berdiri sekarang.\n"
                                   "Puts the structure's corner where you're standing right now.",
                    .type = T::Button});

      schema.node(N{.id = "opacity", .key = "opacity", .category = "main",
                    .title = "Tingkat transparan hologram / Hologram opacity",
                    .type = T::SliderInt, .defaultValue = "45",
                    .currentValue = std::to_string(opacity_),
                    .hasCurrentValue = true, .minValue = "10", .maxValue = "100",
                    .step = "5", .unit = "%"});

      schema.node(N{.id = "outlines", .key = "outlines", .category = "main",
                    .title = "Garis tepi blok / Block outlines",
                    .description = "Tampilkan tepi biru di setiap blok hologram.\n"
                                   "Shows a blue edge on every hologram block.",
                    .type = T::Toggle, .defaultValue = "true",
                    .currentValue = outlinesOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      schema.node(N{.id = "fill", .key = "fill", .category = "main",
                    .title = "Warna isi blok / Fill color",
                    .description = "Blok hologram punya warna transparan di dalamnya. Matikan untuk tampilan garis saja.\n"
                                   "Hologram blocks get a transparent fill color. Turn off for outlines only.",
                    .type = T::Toggle, .defaultValue = "true",
                    .currentValue = fillOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      if (!loadedName_.empty()) addPlacementNodes(schema);
    }

    schema.node(N{.id = "refresh", .key = "refresh", .category = "main",
                  .title = "Perbarui daftar file / Refresh file list",
                  .description = "Scan ulang / Rescanning: " + structuresDir_.string().substr(8),
                  .type = T::Button});

    if (!status_.empty())
      schema.node(N{.id = "status", .category = "main", .title = status_, .type = T::Info});

    // ── Auto Place tab ──────────────────────────────────────────
    if (hologramOk_ && easyPlaceOk_) {
      schema.node(N{.id = "autoplace_warn", .category = "autoplace",
                    .title = "\u26A0\uFE0F  Perhatian sebelum pakai Auto Place / Read before using Auto Place",
                    .description = "Fitur ini otomatis menaruh semua blok struktur secepat mungkin. "
                                   "Di server orang lain, ini bisa dianggap cheat dan kena ban. "
                                   "Gunakan hanya di server milik sendiri atau mode singleplayer.\n\n"
                                   "This feature places every block in the structure automatically, as fast as "
                                   "possible. On someone else's server this can be flagged as cheating and get "
                                   "you banned. Only use it on your own server or in singleplayer.",
                    .type = T::Info});

      schema.node(N{.id = "autoplace_toggle", .key = "autoplace", .category = "autoplace",
                    .title = "Aktifkan Auto Place / Enable Auto Place",
                    .description = "Blok ditaruh otomatis satu per satu sesuai struktur. "
                                   "Kamu tetap harus punya semua blok di inventory.\n"
                                   "Blocks are placed automatically one by one, following the structure. "
                                   "You still need every block in your inventory.",
                    .type = T::Toggle, .defaultValue = "false",
                    .currentValue = autoPlaceOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      schema.node(N{.id = "autoplace_speed", .key = "autoplace_speed", .category = "autoplace",
                    .title = "Kecepatan taruh blok / Placement speed",
                    .type = T::SliderInt, .defaultValue = "20",
                    .currentValue = std::to_string(autoPlaceSpeed_),
                    .hasCurrentValue = true, .minValue = "1", .maxValue = "64",
                    .step = "1", .unit = " blok-blocks/tick"});

      schema.node(N{.id = "autoplace_info", .category = "autoplace",
                    .title = "Cara pakai Auto Place / How to use Auto Place",
                    .description = "1. Muat struktur dan atur posisi hologram dulu.\n"
                                   "2. Pastikan semua blok yang dibutuhkan ada di inventory.\n"
                                   "3. Aktifkan Auto Place — blok langsung ditaruh otomatis.\n"
                                   "4. Matikan kapan saja untuk berhenti.\n\n"
                                   "1. Load a structure and position the hologram first.\n"
                                   "2. Make sure every block it needs is already in your inventory.\n"
                                   "3. Turn on Auto Place — blocks start placing themselves right away.\n"
                                   "4. Turn it off any time to stop.",
                    .type = T::Info});
    }

    // ── Easy Place tab ──────────────────────────────────────────
    if (hologramOk_ && easyPlaceOk_) {
      schema.node(N{.id = "ep_warn", .category = "easyplace",
                    .title = "\u26A0\uFE0F  Perlu diketahui / Good to know",
                    .description = "Easy Place bisa dideteksi sebagai cheat di beberapa server karena "
                                   "cara klik yang tidak wajar. Aman dipakai di world sendiri.\n\n"
                                   "Easy Place can be flagged as cheating on some servers because of its "
                                   "unusual click pattern. Safe to use in your own world.",
                    .type = T::Info});

      schema.node(N{.id = "easyplace", .key = "easyplace", .category = "easyplace",
                    .title = "Easy Place",
                    .description = "Ketuk di area hologram untuk langsung naruh blok di sana. "
                                   "Hanya blok yang sesuai yang ditaruh — pegang dulu di tangan.\n"
                                   "Tap anywhere in the hologram to place its block right there. "
                                   "Only the right block gets placed — hold it first.",
                    .type = T::Toggle, .defaultValue = "false",
                    .currentValue = easyPlaceOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      schema.node(N{.id = "airplace", .key = "airplace", .category = "easyplace",
                    .title = "Naruh blok di udara / Place in mid-air",
                    .description = "Blok bisa ditaruh di udara, meski tidak ada blok di sampingnya.\n"
                                   "A block can be placed in mid-air even with nothing next to it.",
                    .type = T::Toggle, .defaultValue = "true",
                    .currentValue = airPlaceOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      schema.node(N{.id = "autoselect", .key = "autoselect", .category = "easyplace",
                    .title = "Pilih blok otomatis dari inventory / Auto-select from inventory",
                    .description = "Blok yang dibutuhkan langsung dipindah ke hotbar secara otomatis. "
                                   "Kalau tidak ada di inventory, bilang ke kamu.\n"
                                   "The block it needs is moved into the hotbar automatically. "
                                   "If it's nowhere in your inventory, you'll get a message.",
                    .type = T::Toggle, .defaultValue = "true",
                    .currentValue = autoSelectOn_ ? "true" : "false",
                    .hasCurrentValue = true});

      schema.node(N{.id = "ep_cara", .category = "easyplace",
                    .title = "Cara pakai Easy Place / How to use Easy Place",
                    .description = "Arahkan pandangan ke blok hologram, lalu ketuk layar untuk naruh. "
                                   "Ketuk di luar hologram = naruh blok biasa seperti normal.\n"
                                   "Kalau blok yang dipegang salah, ada pesan di layar blok mana yang dibutuhkan.\n"
                                   "Kalau Mode Layer aktif, layer berikutnya mulai otomatis setelah satu layer selesai.\n\n"
                                   "Aim at a hologram block, then tap the screen to place it. "
                                   "Tapping outside the hologram places a normal block as usual.\n"
                                   "If you're holding the wrong block, a message tells you which one it needs.\n"
                                   "With Layer Mode on, the next layer starts automatically once one finishes.",
                    .type = T::Info});
    }

    // ── Material tab ──────────────────────────────────────────
    if (!loadedName_.empty()) {
      size_t total = 0;
      for (const auto &m : materials_) total += m.count;
      schema.node(N{.id = "materials", .category = "materials",
                    .title = loadedName_ + "  (" + sizeText(loaded_) + ", " + std::to_string(total) + " blok/blocks)",
                    .section = "Daftar Material / Materials List", .type = T::Info});
      constexpr size_t kMaxRows = 400;
      for (size_t k = 0; k < materials_.size() && k < kMaxRows; ++k)
        schema.node(N{.id = "m" + std::to_string(k), .category = "materials",
                      .title = std::to_string(materials_[k].count) + "   " + materials_[k].name,
                      .section = "Daftar Material / Materials List", .type = T::Info});
    }

    addSettingsNodesLocked(schema);
    addHelpNodes(schema);

    publishing_ = true;
    if (!mm::setConfigSchemaJson(kModule, schema.toJson()))
      ctx_->logger().warn("BE-Structural: settings page rejected");
    publishing_ = false;
    syncPanelLocked();
  }

  void addPlacementNodes(mm::ConfigSchemaBuilder &schema) {
    using N = mm::ConfigNodeV2;
    using T = mm::ConfigControlTypeV2;
    // Same controls and directions as the panel's Move tab: the D-pad, the Y pair, then rotate and mirror.
    static constexpr const char *kMoves[][3] = {
        {"forward", "\u25B2  Forward", "D-pad (follows your view)"}, {"left", "\u25C0  Left", "D-pad (follows your view)"},
        {"right", "\u25B6  Right", "D-pad (follows your view)"},     {"back", "\u25BC  Back", "D-pad (follows your view)"},
        {"up", "\u25B2  Raise  (+Y)", "Height (Y)"},            {"down", "\u25BC  Lower  (-Y)", "Height (Y)"},
        {"rotate", "Rotate +90\u00B0", "Turn"},                 {"mirror", "Mirror", "Turn"}};
    for (const auto &m : kMoves)
      schema.node(N{.id = m[0], .key = m[0], .category = "place", .title = m[1], .section = m[2],
                    .type = T::Button, .disabled = locked_});

    const char *mode = view_.layers == View::Layers::Single ? "single"
                       : view_.layers == View::Layers::UpTo ? "upto"
                                                            : "all";
    N layers{.id = "layers", .key = "layers", .category = "place", .title = "Show", .section = "Layers",
             .type = T::Choice, .choiceStyle = mm::ConfigChoiceStyleV2::Segmented, .defaultValue = "all",
             .currentValue = mode, .hasCurrentValue = true};
    layers.options = {{.value = "all", .label = "All"}, {.value = "single", .label = "One layer"},
                      {.value = "upto", .label = "Up to layer"}};
    schema.node(std::move(layers));
    schema.node(N{.id = "layer", .key = "layer", .category = "place", .title = "Layer", .section = "Layers",
                  .type = T::SliderInt, .defaultValue = "1", .currentValue = std::to_string(view_.layer + 1),
                  .hasCurrentValue = true, .minValue = "1", .maxValue = std::to_string(loaded_.size[1]),
                  .step = "1"});
    schema.node(N{.id = "layer_up", .key = "layer_up", .category = "place", .title = "Layer up",
                  .section = "Layers", .type = T::Button});
    schema.node(N{.id = "layer_down", .key = "layer_down", .category = "place", .title = "Layer down",
                  .section = "Layers", .type = T::Button});
  }

  // The launcher doesn't restore toggle values between launches, so BE-Structural keeps its own.
  fs::path settingsFile() const { return structuresDir_.parent_path() / "settings.txt"; }

  void loadSettings() {
    std::ifstream in(settingsFile());
    for (std::string key, value; std::getline(in, key, '=') && std::getline(in, value);) {
      if (key == "easyplace") easyPlaceOn_ = value == "1";
      else if (key == "airplace") airPlaceOn_ = value == "1";
      else if (key == "autoselect") autoSelectOn_ = value == "1";
      else if (key == "hologram") hologramOn_ = value == "1";
      else if (key == "textured") texturedOn_ = value == "1";
      else if (key == "outlines") outlinesOn_ = value == "1";
      else if (key == "fill") fillOn_ = value == "1";
      else if (key == "opacity") opacity_ = std::clamp(std::atoi(value.c_str()), 10, 100);
      else if (key == "structure") savedName_ = value;
      else if (key == "origin") haveOrigin_ = std::sscanf(value.c_str(), "%d,%d,%d", &origin_[0], &origin_[1], &origin_[2]) == 3;
      else if (key == "rotation") savedView_.rotation = std::clamp(std::atoi(value.c_str()), 0, 3);
      else if (key == "mirror") savedView_.mirror = value == "1";
      else if (key == "layers") savedView_.layers = static_cast<View::Layers>(std::clamp(std::atoi(value.c_str()), 0, 2));
      else if (key == "layer") savedView_.layer = std::max(0, std::atoi(value.c_str()));
      else if (key == "locked") locked_ = value == "1";
      else if (key == "autolock") autoLockOn_ = value == "1";
      else if (key == "autolock_pct") autoLockPct_ = std::clamp(std::atoi(value.c_str()), 1, 100);
      else if (key == "remember") rememberOn_ = value == "1";
      else if (key == "lookat") lookOn_ = value == "1";
    }
  }

  void saveSettingsLocked() {
    std::ofstream(settingsFile()) << "easyplace=" << easyPlaceOn_ << "\nairplace=" << airPlaceOn_ << "\nautoselect=" << autoSelectOn_ << "\nhologram=" << hologramOn_ << "\ntextured=" << texturedOn_
                                  << "\noutlines=" << outlinesOn_ << "\nfill=" << fillOn_ << "\nopacity=" << opacity_ << "\n"
                                  << "structure=" << loadedName_ << "\norigin=" << origin_[0] << ',' << origin_[1] << ','
                                  << origin_[2] << "\nrotation=" << view_.rotation << "\nmirror=" << view_.mirror
                                  << "\nlayers=" << static_cast<int>(view_.layers) << "\nlayer=" << view_.layer
                                  << "\nlocked=" << locked_ << "\nautolock=" << autoLockOn_
                                  << "\nautolock_pct=" << autoLockPct_ << "\nremember=" << rememberOn_
                                  << "\nlookat=" << lookOn_ << "\n";
  }

  void syncPanelLocked() { panel_.setVisible(controls_); }

  // The look-at card reads the block under the crosshair only while it is on and BE-Structural is enabled.
  void applyLookLocked() {
    if (lookOn_ && enabled_) {
      hologram::setLookListener([this](const hologram::LookInfo &info) { waila_.update(info); });
    } else {
      hologram::setLookListener(nullptr);
      waila_.update({});
    }
  }

  pl::mod::ModContext *ctx_ = nullptr;
  MaterialsPanel panel_;
  LookCard waila_;
  bool lookOn_ = true;
  bool hologramOk_ = false, hologramOn_ = true, texturedOn_ = false, outlinesOn_ = true, fillOn_ = true;
  bool easyPlaceOk_ = false, easyPlaceOn_ = false, airPlaceOn_ = true, autoSelectOn_ = true;
  bool autoPlaceOn_ = false;
  int autoPlaceSpeed_ = 20;
  int opacity_ = 45;
  View view_;
  // Placement kept across launches: the structure's world origin, and the name/view read at start-up.
  std::array<int, 3> origin_{};
  bool haveOrigin_ = false, locked_ = false;
  bool autoLockOn_ = true, rememberOn_ = true;
  int autoLockPct_ = 10;
  int lastPct_ = -1;
  bool originTyped_ = false;  // build progress at the last report, -1 until the structure's first check
  std::string savedName_;
  View savedView_;
  fs::path structuresDir_;
  // Recursive: the launcher may call back into onSetting while a settings page is being set.
  std::recursive_mutex mu_;
  bool publishing_ = false;
  bool enabled_ = true;
  bool controls_ = true;
  std::vector<std::string> files_;
  std::string status_;
  Structure loaded_;
  std::string loadedName_;
  std::vector<Material> materials_;
};

}  // namespace bestructural

PL_REGISTER_MOD(bestructural::Mod, bestructural::Mod::instance())
