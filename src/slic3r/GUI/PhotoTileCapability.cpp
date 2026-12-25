// 照片磚機器能力判定——單一來源實作。規格見 PhotoTileCapability.hpp 檔頭。

#include "PhotoTileCapability.hpp"

#include "GUI_App.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r { namespace GUI {

// photo_tile_capability_of_config() 住 libslic3r/GCode/PingPhotoTilePost.cpp（命令列切片也要用同一份判定）。

PhotoTileCapability photo_tile_capability_of(const Preset& preset)
{
    return photo_tile_capability_of_config(preset.config, preset.name);
}

PhotoTileCapability photo_tile_capability_of_selected_printer()
{
    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        return PhotoTileCapability();
    return photo_tile_capability_of(bundle->printers.get_edited_preset());
}

bool current_printer_is_photo_tile()
{
    return photo_tile_capability_of_selected_printer().is_photo_tile;
}

}} // namespace Slic3r::GUI
