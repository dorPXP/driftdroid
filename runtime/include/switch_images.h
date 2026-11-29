// Pictures from the internet for the Switch launcher (Mii faces, mod thumbnails). The files are
// fetched and decoded on two background threads; the main thread only uploads the finished pixels.
// Nothing here blocks a frame. Without a connection (or with a DNS filter that blocks the site) the
// picture simply never arrives and the caller keeps drawing its stand-in.
#pragma once

#include <imgui.h>

#include <filesystem>
#include <string>

namespace SwitchImages {

// [ensureNetwork] is called on the main thread before the first request goes out, so the caller can open
// its socket session. [caBundle] is cacert.pem.
void Configure(const std::filesystem::path& caBundle, void (*ensureNetwork)());

// Call once per frame (limits how many pictures are uploaded to the GPU in a single frame).
void NewFrame();

// The texture of https://[host][path], or 0 while it is loading or when it could not be loaded. The first
// call for a picture starts the download. Safe to call every frame. With [jsonField], the answer is a JSON
// object and the picture is the base64 text in that field (how rwfc.net hands out Mii pictures).
ImTextureID Get(const std::string& host, const std::string& path, const char* jsonField = nullptr);

// Joins the worker threads. Call before the network is closed.
void Stop();

}  // namespace SwitchImages
