#pragma once

#include "zipfile.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bestructural {

// Same order as kDir / kCorner in mesh.cpp.
enum class Face : int { Up = 0, Down, North, South, West, East };

struct Tile {
  uint16_t x = 0, y = 0, w = 0, h = 0;  // pixel rectangle in the atlas
};

// One block's entry of the resource pack's blocks.json: the terrain-texture key of every face of the unrotated model.
struct BlockModel {
  std::array<std::string, 6> faces;
  std::array<std::string, 6> carried;  // the "carried_textures" (held-item look), empty when the block has none
};

// Our own texture atlas, built at run time from the textures of the installed game (nothing from it is shipped).
struct TextureAtlas {
  std::string stamp;  // identifies the game build the atlas was made from
  int width = 0, height = 0;
  std::vector<uint8_t> rgba;                             // width * height * 4
  std::unordered_map<std::string, std::vector<Tile>> tiles;  // terrain_texture.json key -> its variants, in order
  std::unordered_map<std::string, BlockModel> blocks;       // block name (no namespace) -> faces
};

// The vanilla resource pack inside a game apk (assets/resource_packs/vanilla/) or a plain resource_pack/ zip.
// Several archives (an apk and its splits) are read as one overlaid file system, first match wins.
class ResourcePack {
public:
  bool open(const std::string &archivePath, std::string &error) { return open(std::vector<std::string>{archivePath}, error); }
  bool open(const std::vector<std::string> &archivePaths, std::string &error);
  bool read(const std::string &relPath, std::vector<uint8_t> &out, std::string &error) const;
  // Every pack layer's copy of `relPath`, oldest first, for files the game merges (blocks.json, terrain_texture.json).
  std::vector<std::vector<uint8_t>> readLayers(const std::string &relPath) const;

private:
  struct Part {
    std::unique_ptr<ZipArchive> zip;
    // Newest first. The game stacks vanilla_<version>/ packs (1.14 ... 1.26.50) over vanilla/, newer ones winning.
    std::vector<std::string> roots;
  };
  bool readAt(size_t part, const std::string &root, const std::string &relPath, std::vector<uint8_t> &out) const;
  std::vector<Part> parts_;
  mutable std::unordered_map<std::string, std::vector<uint8_t>> bundles_;  // "part:bundle path" -> its bytes (empty: none)
};

// Newer games (1.26+) keep each pack folder's files in one "__brarchive/<folder>.brarchive": a 16-byte header (magic,
// count, version), `count` 256-byte entries (name length, name, then data offset and size as the last 8 bytes), then
// the data. Copies `name` out of such a bundle.
bool readBrArchive(const std::vector<uint8_t> &bundle, std::string_view name, std::vector<uint8_t> &out);

// Changes whenever the archive is replaced (game update): file name, size, modification time.
std::string archiveStamp(const std::string &archivePath);
std::string archiveStamp(const std::vector<std::string> &archivePaths);

// Reads blocks.json, terrain_texture.json and the textures they name, packs them into one atlas.
// Flipbook strips contribute their first frame. Grass, foliage and water get a fixed default tint baked in.
bool buildAtlas(const ResourcePack &pack, const std::string &stamp, TextureAtlas &out, std::string &error);

bool saveAtlas(const TextureAtlas &atlas, const std::string &path);
// False when the file is missing, damaged or was made for another `stamp`.
bool loadAtlas(const std::string &path, const std::string &stamp, TextureAtlas &out);

}  // namespace bestructural
