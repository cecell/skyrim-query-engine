// Pure helpers of the navmesh ops drop-navmesh, undelete-navmesh and delete-navmesh (ops_navops.inc has the ops): the patch
// name rule, dropping a navmesh to the bottom of the world, which cells are relevant, which doors stand in them, what a
// navmesh path list (NVPP) names, and the door-marker check. Nothing here reads a plugin.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "edit/nav_finalize.h"

namespace skqe::edit::navops {

constexpr float kDropZ = -29999.0f;   // the lowest vertex of a dropped navmesh
constexpr size_t kMaxPatchName = 80;  // characters, extension included

// A file name without its extension ("Some Mod.esp" -> "Some Mod").
std::string BaseName(const std::string& file);

struct PatchNameResult {
    bool ok = false;
    std::string name;  // with ".esp"
    bool camelCased = false;
    int truncatedBy = 0;  // characters taken off the end of each base name
    std::string why;      // when not ok
};
// The suggested patch name. Base names without extensions. Scope pair: "<dropped>-<override> patch.esp" (no override plugin:
// "<dropped> patch.esp"); scope load order: "<dropped> LO NAVM patch.esp". More than kMaxPatchName characters: camel case with the
// spaces removed (each word's first letter capital, the rest as it is); still too long: every base name loses the same number of
// characters from its end until it fits (a name left with no character: refused).
// A base name that already ends in " patch" loses it (the name adds its own).
PatchNameResult PatchName(const std::string& droppedBase, const std::string& overrideBase, bool loadOrderScope);

// Shifts every vertex down by the same amount so the lowest one sits at kDropZ exactly. The shape is kept. Returns false when
// the navmesh has no vertex. *shift is the amount added to every z (0 when the lowest vertex was there already).
bool DropToFloor(navfin::Nav* n, float* shift, float* lowestBefore);
// The same on the bytes of an NVNM (the vertices are at byte 16: a count, then x y z floats): only the z floats change.
bool DropNvnmBytes(std::vector<uint8_t>* nvnm, float* shift, float* lowestBefore, size_t* vertices);

// The grid cell of a position (4096 units wide).
int32_t GridOf(float v);

// Removes every edge link whose target is `target` (the link table keeps no gap: the last entry takes the freed place), and
// clears the triangle edges that used them. Returns how many were removed.
size_t RemoveLinksTo(navfin::Nav* n, navfin::Handle target);

// Whether a NVPP subrecord (path list) names the FormID (as the plugin stores it) in a path or as a road marker.
bool NvppNames(const uint8_t* d, size_t n, uint32_t stored);
// How a NVPP subrecord uses the FormID (as the plugin stores it): in how many of its paths (a path counts once) and as how many road markers.
struct NvppUse {
    size_t paths = 0;
    size_t roadMarkers = 0;
};
NvppUse NvppPathsNaming(const uint8_t* d, size_t n, uint32_t stored);

// --- door markers ------------------------------------------------------------------------------------------------------

// A door whose teleport marker (the XTEL position its partner holds) has to land on a live navmesh.
struct MarkerDoor {
    std::string door, partner;
    navfin::V3 marker;
};
// The doors whose marker lay on `droppedBefore` (the navmesh as it was before the drop) and now lies on none of `live` (the cell's
// other live navmeshes, as they are now): a door link needs a triangle within -64 < dz <= 180 of the marker (FindTriangleAt).
std::vector<MarkerDoor> MarkersLeftOnNothing(const std::vector<MarkerDoor>& doors, const navfin::Nav& droppedBefore,
                                             const std::vector<const navfin::Nav*>& live);

// --- the box of a navmesh ------------------------------------------------------------------------------------------------

// The box (min xyz, max xyz) of the vertices the triangles of `n` use. False: the navmesh has no triangles.
bool TriangleBox(const navfin::Nav& n, navfin::V3* lo, navfin::V3* hi);

}  // namespace skqe::edit::navops
