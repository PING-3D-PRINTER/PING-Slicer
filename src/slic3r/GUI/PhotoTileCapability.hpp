#ifndef slic3r_GUI_PhotoTileCapability_hpp_
#define slic3r_GUI_PhotoTileCapability_hpp_

// =====================================================================
// 照片磚「機器能力判定」單一來源（C-1，2026-08-01 二版・照片磚線 PT）
//
// 為什麼要收斂成一支：現況是各處自己用機型名字串判（自動選機 resolver 在
// GUI_App.cpp、後處理閘門在 BackgroundSlicingProcess.cpp、拖放在 Plater.cpp），
// 判準一旦漂移就會出現「這裡認得、那裡不認得」的鬼故事。Codex C 案審查 #15
// 明確要求收斂成 **單一 capability predicate**，供拖放／側卡／生成共用。
//
// 判準（沿用全庫既有慣例，不改 preset schema——那會動到整包 bundle，超出最小改）：
//   混色機（is_mixing）        ：printer_model 含「同進」
//   Classic 前代（is_classic） ：printer_model 以「DUAL」開頭（Marlin 韌體，照片磚不支援）
//   照片磚機（is_photo_tile）  ：含「同進照片磚」**且** 家族合法（FD/FF）**且** 口徑合法
//   模式                       ：FD→dual（M6051）／FF→quad（M6052）
//   口徑                       ：一律讀 effective nozzle_diameter（機器實際噴嘴），不是面板選的值
//
// 【2026-08-01 二版改了什麼（Codex 重要 #10）】
//   ① 原本 marker 命中就 is_photo_tile=true——**家族空的也算**。現在家族與口徑不合法一律不算，
//      並把不算的理由寫進 reject_reason（不是靜默消失，診斷才追得到）。
//   ② 口徑限定 {0.4, 0.6, 1.0}（現行五台照片磚機的全集）。日後加新口徑＝改 LEGAL_NOZZLES 一行；
//      沒改就會在 reject_reason 看到「口徑不在合法集合」，不會變成鬼故事。
//   ③ 提供吃 DynamicPrintConfig 的純函式，讓 **後處理閘門**（BackgroundSlicingProcess，
//      原本自己 find("同進")）與 GUI 共用同一份判定。
// preset 欄位化（phototile_mode）列為後續硬化項，不擋 C 案。
// =====================================================================

#include "libslic3r/GCode/PingPhotoTilePost.hpp"

#include <string>

namespace Slic3r {
class Preset;
namespace GUI {

// 結構與純函式判定住 libslic3r（命令列切片也要問同一份判定，牌 c-1223-PTCLI-01）；這裡只負責 GUI 端的取用。
using Slic3r::PhotoTileCapability;
using Slic3r::photo_tile_capability_of_config;

// 單一判定：任一 preset
PhotoTileCapability photo_tile_capability_of(const Preset& preset);
// 單一判定：目前選中的機器（拖放／側卡／生成三處都該問這個）
PhotoTileCapability photo_tile_capability_of_selected_printer();
// 便利型（等價於 photo_tile_capability_of_selected_printer().is_photo_tile）
bool current_printer_is_photo_tile();

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PhotoTileCapability_hpp_
