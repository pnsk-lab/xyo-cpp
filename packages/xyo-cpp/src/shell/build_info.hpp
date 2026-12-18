// xyo-cpp: ランチャー「ビルド情報」— コンパイル時ケイパビリティと
// GPU 実行時プローブの収集。Qt/SDL 非依存のデータのみを返し、
// 実際のウィジェット描画は QML 側が行う。
#pragma once

#include <string>
#include <vector>

namespace xyo {

enum class BuildInfoState {
    Ok,         // 利用可能
    Warn,       // 利用可能だが opt-in / 条件付き
    Ng,         // このビルド/環境では利用不可
    Info,       // 参考情報・未検出
};

struct BuildInfoItem {
    std::string group;    // セクション見出し（表示順を保持）
    std::string label;    // 項目名
    std::string value;    // 値・補足
    BuildInfoState state = BuildInfoState::Info;
};

/// コンパイル時定義と環境変数から即時に分かる項目を返す。
/// gpu が nullptr または各 probed フラグが false の項目は「未検出」表示。
std::vector<BuildInfoItem> collectBuildInfo(const struct GpuRuntimeInfo* gpu);

/// GPU 実行時プローブ結果。各 probe は対応フィールドだけを埋める。
struct GpuRuntimeInfo {
    bool glProbed = false;    // probeGlGpu 実行済み
    bool vkProbed = false;    // probeVulkanGpu 実行済み

    // --- OpenGL（SDL の非表示ウィンドウ + GL コンテキストで検出）---
    bool glContextOk = false;     // GL コンテキストを作成できた
    bool glRendererGpu = false;   // GL_RENDERER が非ソフトウェア
    int  glMajor = 0, glMinor = 0; // GL バージョン
    std::string glRenderer;       // GL_RENDERER 文字列
    std::string sdlRenderer;      // SDL レンダラ名（"opengl" 等）
    std::string glNote;           // プローブ失敗理由など

    // --- Vulkan（gpu::vulkanExecSupported と同じ判定）---
    bool vulkanCompiled = false;  // XYO_GPU_VULKAN ビルド
    bool vulkanOk = false;        // デバイス + パイプライン確保に成功
};

/// Vulkan compute executor の利用可否をプローブする。
/// ウィンドウ不要でどのスレッドからでも呼べる（内部で一度だけ初期化）。
void probeVulkanGpu(GpuRuntimeInfo& out);

/// SDL 非表示ウィンドウで OpenGL の実バージョン/レンダラをプローブする。
/// XYO_PEN_GL && XYO_HAVE_SDL2 ビルドでのみ意味を持つ。
/// 注意: macOS ではメインスレッドから呼ぶこと（Cocoa の制約）。
void probeGlGpu(GpuRuntimeInfo& out);

} // namespace xyo
