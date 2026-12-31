#include <doctest/doctest.h>

#include "engine/systems/camera_system.hpp"
#include "engine/systems/core_system.hpp"
#include "engine/systems/draw_system.hpp"
#include "engine/systems/engine_kernel.hpp"
#include "engine/systems/gpu_command_buffer.hpp"
#include "engine/systems/graphics_device_system.hpp"
#include "engine/systems/image_store.hpp"
#include "engine/systems/model_import.hpp"
#include "engine/systems/object_manager.hpp"
#include "engine/systems/renderer_system.hpp"
#include "engine/systems/shadow_mesh.hpp"
#include "engine/systems/text_system.hpp"
#include <array>
#include <glm/gtc/matrix_transform.hpp>
#include <limits>
#include <memory>

namespace
{
    // A cube the way the MAKE OBJECT primitives build one: four vertices per face, none shared between faces.
    dbc::MeshGeometry ShadowCube()
    {
        dbc::MeshGeometry Geometry;
        const auto AddFace = [&](const dbc::Vec3& N, const dbc::Vec3& U, const dbc::Vec3& V)
        {
            const auto First = static_cast<uint32_t>(Geometry.Vertices.size());
            for (const auto& [SignU, SignV] : {std::pair{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}})
                Geometry.Vertices.push_back(dbc::Vec3{N.X + U.X * SignU + V.X * SignV, N.Y + U.Y * SignU + V.Y * SignV,
                                                      N.Z + U.Z * SignU + V.Z * SignV});
            Geometry.Indices.insert(Geometry.Indices.end(), {First, First + 1, First + 2, First, First + 2, First + 3});
        };
        const dbc::Vec3 X{1.0f, 0.0f, 0.0f};
        const dbc::Vec3 Y{0.0f, 1.0f, 0.0f};
        const dbc::Vec3 Z{0.0f, 0.0f, 1.0f};
        const dbc::Vec3 NegX{-1.0f, 0.0f, 0.0f};
        const dbc::Vec3 NegY{0.0f, -1.0f, 0.0f};
        const dbc::Vec3 NegZ{0.0f, 0.0f, -1.0f};
        AddFace(X, Y, Z);
        AddFace(NegX, Z, Y);
        AddFace(Y, Z, X);
        AddFace(NegY, X, Z);
        AddFace(Z, X, Y);
        AddFace(NegZ, Y, X);
        return Geometry;
    }

    struct ShadowVolumeCounts
    {
        std::size_t Vertices = 0;
        std::size_t NearCapTriangles = 0;
        std::size_t Triangles = 0;
    };

    ShadowVolumeCounts ExtrudedCounts(const dbc::MeshGeometry& Geometry, const dbc::Vec3& Light)
    {
        std::vector<uint8_t> Lit;
        std::vector<dbc::Vec3> Vertices;
        std::vector<uint32_t> NearCapIndices;
        std::vector<uint32_t> Indices;
        dbc::ExtrudeShadowMesh(dbc::BuildShadowTopology(Geometry), Geometry.Vertices, Light, 100.0f, Lit, Vertices,
                               NearCapIndices, Indices);
        return ShadowVolumeCounts{Vertices.size(), NearCapIndices.size() / 3,
                                  (NearCapIndices.size() + Indices.size()) / 3};
    }

    int Submissions = 0;
    int Cancellations = 0;

    bool SDLCALL Submit(SDL_GPUCommandBuffer*)
    {
        ++Submissions;
        return true;
    }

    bool SDLCALL Cancel(SDL_GPUCommandBuffer*)
    {
        ++Cancellations;
        return true;
    }
} // namespace

TEST_CASE("A shadow volume extrudes the lit faces and only the edges they do not share")
{
    const dbc::MeshGeometry Cube = ShadowCube();
    const dbc::ShadowTopology Topology = dbc::BuildShadowTopology(Cube);
    CHECK(Topology.Points.size() == 8);
    CHECK(Topology.Faces.size() == 36);
    // The twelve edges of the cube and the diagonal of each face.
    CHECK(Topology.Edges.size() == 18);
    // From above only the top is lit: its two triangles for each cap, and two for each of the four edges around it.
    const ShadowVolumeCounts Above = ExtrudedCounts(Cube, dbc::Vec3{0.0f, 10.0f, 0.0f});
    CHECK(Above.Vertices == 16);
    CHECK(Above.NearCapTriangles == 2);
    CHECK(Above.Triangles == 12);
    // From a corner three faces are lit, and the six edges of their outline remain.
    CHECK(ExtrudedCounts(Cube, dbc::Vec3{10.0f, 10.0f, 10.0f}).Triangles == 24);
    // From inside, no face is lit.
    CHECK(ExtrudedCounts(Cube, dbc::Vec3{}).Triangles == 0);
}

TEST_CASE("A shadow volume places its vertices along the light's rays")
{
    dbc::MeshGeometry Triangle;
    Triangle.Vertices = {dbc::Vec3{0.0f, 0.0f, 0.0f}, dbc::Vec3{0.0f, 0.0f, 1.0f}, dbc::Vec3{1.0f, 0.0f, 0.0f}};
    const dbc::ShadowTopology Topology = dbc::BuildShadowTopology(Triangle);
    std::vector<uint8_t> Lit;
    std::vector<dbc::Vec3> Vertices;
    std::vector<uint32_t> NearCapIndices;
    std::vector<uint32_t> Indices;
    dbc::ExtrudeShadowMesh(Topology, Triangle.Vertices, dbc::Vec3{0.0f, 10.0f, 0.0f}, 100.0f, Lit, Vertices,
                           NearCapIndices, Indices);
    // An open triangle has two caps and three sides of two triangles each. The near cap comes apart, on near vertices.
    CHECK(NearCapIndices.size() == 3);
    for (const uint32_t Index : NearCapIndices)
        CHECK(Index % 2 == 0);
    CHECK(Indices.size() == 7 * 3);
    REQUIRE(Vertices.size() == 6);
    for (std::size_t Point = 0; Point < Topology.Points.size(); ++Point)
    {
        const dbc::Vec3& Source = Triangle.Vertices[Topology.Points[Point]];
        const dbc::Vec3& Near = Vertices[Point * 2];
        const dbc::Vec3& Far = Vertices[Point * 2 + 1];
        const dbc::Vec3 Pushed = dbc::Vec3Sub(Near, Source);
        CHECK(std::sqrt(dbc::Vec3Dot(Pushed, Pushed)) == doctest::Approx(0.1f));
        const dbc::Vec3 Along = dbc::Vec3Sub(Far, Near);
        CHECK(std::sqrt(dbc::Vec3Dot(Along, Along)) == doctest::Approx(100.0f));
        const dbc::Vec3 Ray = dbc::Vec3Normalize(dbc::Vec3Sub(Source, dbc::Vec3{0.0f, 10.0f, 0.0f}));
        CHECK(dbc::Vec3Dot(dbc::Vec3Normalize(Along), Ray) == doctest::Approx(1.0f));
    }

    // A point on the light still extrudes, away from it in some direction.
    Vertices.clear();
    NearCapIndices.clear();
    Indices.clear();
    dbc::ExtrudeShadowMesh(Topology, Triangle.Vertices, Triangle.Vertices[0], 100.0f, Lit, Vertices, NearCapIndices,
                           Indices);
    for (const dbc::Vec3& Vertex : Vertices)
        CHECK(std::isfinite(Vertex.X + Vertex.Y + Vertex.Z));
}

TEST_CASE("A shadow volume leaves unmatched the edges that faces do not cancel")
{
    // Two faces lit from one side, both going around their shared edge the same way: it keeps a side for each, as
    // two separate triangles would.
    dbc::MeshGeometry Fold;
    Fold.Vertices = {dbc::Vec3{0.0f, 0.0f, 0.0f}, dbc::Vec3{1.0f, 0.0f, 0.0f}, dbc::Vec3{0.0f, 0.0f, 1.0f},
                     dbc::Vec3{0.0f, -1.0f, 1.0f}};
    Fold.Indices = {0, 1, 2, 0, 1, 3};
    const dbc::Vec3 Below{0.0f, -10.0f, 1.0f};
    CHECK(ExtrudedCounts(Fold, Below).Triangles == 2 * 8);

    // A third lit face on that edge, going the other way, cancels one of those sides and its own: three separate
    // triangles would have 24.
    dbc::MeshGeometry Fin = Fold;
    Fin.Vertices.push_back(dbc::Vec3{0.0f, -2.0f, 0.0f});
    Fin.Indices.insert(Fin.Indices.end(), {1, 0, 4});
    CHECK(ExtrudedCounts(Fin, Below).Triangles == 20);

    // Vertices at one place that different bones move apart stay apart, with their sides.
    dbc::MeshGeometry Skinned;
    Skinned.Vertices = {dbc::Vec3{0.0f, 0.0f, 0.0f}, dbc::Vec3{1.0f, 0.0f, 0.0f}, dbc::Vec3{0.0f, 0.0f, 1.0f},
                        dbc::Vec3{0.0f, 0.0f, 0.0f}, dbc::Vec3{1.0f, 0.0f, 0.0f}, dbc::Vec3{0.0f, 0.0f, -1.0f}};
    Skinned.Indices = {0, 2, 1, 3, 4, 5};
    const dbc::Vec3 Above{0.0f, 10.0f, 0.0f};
    // Unskinned, the two triangles share their edge...
    CHECK(ExtrudedCounts(Skinned, Above).Triangles == 2 * 2 + 4 * 2);
    Skinned.BoneInfluences.resize(6);
    for (std::size_t Vertex = 0; Vertex < 6; ++Vertex)
    {
        Skinned.BoneInfluences[Vertex].Indices[0] = Vertex < 3 ? 0 : 1;
        Skinned.BoneInfluences[Vertex].Weights[0] = 1.0f;
    }
    // ... skinned to different bones, they do not.
    CHECK(ExtrudedCounts(Skinned, Above).Triangles == 2 * 8);
}

TEST_CASE("GPU command ownership submits acquired window images even on abandonment")
{
    Submissions = 0;
    Cancellations = 0;
    auto* Handle = reinterpret_cast<SDL_GPUCommandBuffer*>(std::uintptr_t{1});
    const dbc::GpuCommandBuffer::Operations Calls{Submit, Cancel};
    {
        dbc::GpuCommandBuffer Commands(Handle, Calls);
    }
    CHECK(Cancellations == 1);
    CHECK(Submissions == 0);
    {
        dbc::GpuCommandBuffer Commands(Handle, Calls);
        Commands.SetSwapchainAcquired();
        Commands.Abandon();
        Commands.Abandon();
    }
    CHECK(Cancellations == 1);
    CHECK(Submissions == 1);
    {
        dbc::GpuCommandBuffer Commands(Handle, Calls);
        Commands.SetSwapchainAcquired();
        REQUIRE(Commands.Submit());
    }
    CHECK(Submissions == 2);
    CHECK(Cancellations == 1);
}

TEST_CASE("Render views share asymmetric projection between CPU culling and HiDPI viewport")
{
    const glm::mat4 Projection = glm::frustumLH_ZO(-0.5f, 1.5f, -1.0f, 1.0f, 1.0f, 100.0f);
    const dbc::RenderView View{glm::mat4(1.0f), Projection, Projection, {10.0f, 15.0f, 40.0f, 30.0f}, 80, 60, 160, 120};
    REQUIRE(View.Valid());
    const auto Viewport = View.PhysicalViewport();
    CHECK(Viewport.x == 20);
    CHECK(Viewport.y == 30);
    CHECK(Viewport.w == 80);
    CHECK(Viewport.h == 60);
    const auto Scissor = View.PhysicalScissor();
    CHECK(Scissor.x == 20);
    CHECK(Scissor.y == 30);
    CHECK(Scissor.w == 80);
    CHECK(Scissor.h == 60);
    const glm::vec3 Point{0.5f, 0.0f, 2.0f};
    SDL_FPoint Pixel{};
    REQUIRE(View.Project(Point, Pixel));
    const auto Clip = Projection * glm::vec4(Point, 1.0f);
    CHECK(Pixel.x == doctest::Approx(10.0f + (Clip.x / Clip.w + 1.0f) * 20.0f));
    CHECK(Pixel.y == 30.0f);
    CHECK(View.ContainsSphere(Point, 0.1f));
    CHECK_FALSE(View.ContainsSphere({-4.0f, 0.0f, 2.0f}, 0.1f));
    CHECK_FALSE(View.ContainsSphere({0.0f, 0.0f, 101.0f}, 0.1f));
    const dbc::RenderView Resized{View.WorldToView, Projection, Projection, View.LogicalViewport, 80, 60, 240, 180};
    CHECK_FALSE(View == Resized);
}

TEST_CASE("Two borrowed GPU views advance simulation once and finalize once")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("render-views", 80, 60));
    Kernel.ConfigureRuntimeCompatibility(dbc::RuntimeCompatibilityPolicy::Classic());
    REQUIRE(Kernel.Core().EnsureInitialized());
    std::string InitialSizeError;
    REQUIRE(Kernel.Core().SetWindowSize(80, 60, &InitialSizeError));
    Kernel.Camera().SetAutoCamOff();
    REQUIRE_MESSAGE(Kernel.Camera().PositionCamera(0.0f, 0.0f, 0.0f, &InitialSizeError), InitialSizeError);
    REQUIRE_MESSAGE(Kernel.Camera().SetCameraView(20, 15, 60, 45, &InitialSizeError), InitialSizeError);
    REQUIRE_MESSAGE(Kernel.Camera().SetBackdropColor(0, &InitialSizeError), InitialSizeError);
    Kernel.Objects().MakeObjectCube(1, 1.0f);
    Kernel.Objects().PositionObject(1, 0.0f, 0.0f, 5.0f);
    REQUIRE(Kernel.Objects().SetObjectLight(1, 0));
    Kernel.Objects().ColorObject(1, 0x00FF00);
    REQUIRE(Kernel.Objects().SetObjectKeyframe(1, 0));
    REQUIRE(Kernel.Objects().SetObjectKeyframe(1, 100));
    REQUIRE(Kernel.Objects().SetObjectFrame(1, 0));
    REQUIRE(Kernel.Objects().PlayObject(1));
    Kernel.Objects().MakeObjectCube(2, 1.0f);
    REQUIRE(Kernel.Objects().SetObjectKeyframe(2, 0));
    REQUIRE(Kernel.Objects().SetObjectKeyframe(2, 100));
    REQUIRE(Kernel.Objects().SetObjectFrame(2, 0));
    REQUIRE(Kernel.Objects().PlayObject(2));
    Kernel.Objects().HideObject(2);
    REQUIRE(Kernel.Objects().MakeObjectPlain(3, 2.0f, 2.0f));
    Kernel.Objects().PositionObject(3, 0.0f, 0.0f, 7.0f);
    REQUIRE(Kernel.Objects().SetReflectionShadingOn(3));
    REQUIRE(Kernel.Objects().MakeParticles(1, 0, 50, 2.0f));
    REQUIRE(Kernel.Objects().PositionParticles(1, 0.0f, 0.0f, -10.0f));
    REQUIRE(Kernel.Gpu().EnsureGpuDepthTarget(160, 120));
    REQUIRE(Kernel.Gpu().EnsureGpuCaptureTarget(160, 120));
    auto* Device = Kernel.Gpu().GpuDevice();
    const auto Format = SDL_GetGPUSwapchainTextureFormat(Device, Kernel.Core().Window());
    const dbc::GpuRenderTarget Target{Kernel.Gpu().GpuCaptureTexture(),
                                      Kernel.Gpu().GpuDepthTexture(),
                                      Format,
                                      Kernel.Gpu().GpuDepthFormat(),
                                      160,
                                      120};
    Kernel.Text().DrawText(0, 0, "same frame");
    const auto QueuedTextCount = [&]()
    {
        int Count = 0;
        Kernel.Text().ForEachDebugTextLine([&](const auto&) { ++Count; });
        return Count;
    };
    auto Frame = Kernel.Renderer().PrepareFrame(0.1);
    CHECK(QueuedTextCount() == 1);
    const auto* Emitter = Kernel.Objects().GetParticles(1);
    REQUIRE(Emitter != nullptr);
    const auto SimulationTime = Emitter->SimulationTime;
    const auto RandomState = Emitter->RandomState;
    CHECK(SimulationTime == doctest::Approx(0.00503f));
    CHECK(Kernel.Objects().GetObject(1)->AnimTimeSeconds == doctest::Approx(0.1));
    CHECK(Kernel.Objects().GetObject(2)->AnimTimeSeconds == 0.0);
    const auto FirstView = Kernel.Renderer().CameraView(160, 120);
    REQUIRE_MESSAGE(Kernel.Camera().PositionCamera(20.0f, 0.0f, 0.0f, &InitialSizeError), InitialSizeError);
    const auto SecondView = Kernel.Renderer().CameraView(160, 120);
    SDL_GPUTransferBufferCreateInfo TransferInfo{};
    TransferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    TransferInfo.size = 512;
    auto* Transfer = SDL_CreateGPUTransferBuffer(Device, &TransferInfo);
    REQUIRE(Transfer != nullptr);

    struct TransferCleanup
    {
        SDL_GPUDevice* Device;
        SDL_GPUTransferBuffer* Transfer;

        ~TransferCleanup()
        {
            SDL_ReleaseGPUTransferBuffer(Device, Transfer);
        }
    } Cleanup{Device, Transfer};

    auto* RawCommands = SDL_AcquireGPUCommandBuffer(Device);
    REQUIRE(RawCommands != nullptr);
    dbc::GpuCommandBuffer Commands(RawCommands);
    const auto CaptureCenter = [&](Uint32 Offset)
    {
        auto* Copy = SDL_BeginGPUCopyPass(RawCommands);
        REQUIRE(Copy != nullptr);
        SDL_GPUTextureRegion Region{};
        Region.texture = Target.Color;
        Region.x = 80;
        Region.y = 60;
        Region.w = Region.h = Region.d = 1;
        SDL_GPUTextureTransferInfo Destination{};
        Destination.transfer_buffer = Transfer;
        Destination.offset = Offset;
        SDL_DownloadFromGPUTexture(Copy, &Region, &Destination);
        SDL_EndGPUCopyPass(Copy);
    };
    REQUIRE(Kernel.Renderer().RenderPreparedView(FirstView, Target, RawCommands, Frame));
    const auto FirstTriangles = Kernel.Renderer().CachedWorldTris().size();
    CHECK(FirstTriangles > 0);
    CaptureCenter(0);
    REQUIRE(Kernel.Renderer().RenderPreparedView(SecondView, Target, RawCommands, Frame));
    CHECK(Kernel.Renderer().CachedWorldTris().empty());
    CaptureCenter(256);
    CHECK(Frame.Views == 2);
    CHECK(QueuedTextCount() == 1);
    CHECK(Emitter->SimulationTime == SimulationTime);
    CHECK(Emitter->RandomState == RandomState);
    CHECK(Kernel.Objects().GetObject(1)->AnimTimeSeconds == doctest::Approx(0.1));
    REQUIRE(Commands.Submit());
    REQUIRE(SDL_WaitForGPUIdle(Device));
    auto* Pixels = static_cast<const Uint8*>(SDL_MapGPUTransferBuffer(Device, Transfer, false));
    REQUIRE(Pixels != nullptr);
    CHECK(Pixels[1] > 200);
    CHECK(Pixels[0] < 20);
    CHECK(Pixels[2] < 20);
    CHECK(Pixels[256] < 20);
    CHECK(Pixels[257] < 20);
    CHECK(Pixels[258] < 20);
    SDL_UnmapGPUTransferBuffer(Device, Transfer);
    Kernel.Renderer().FinalizeFrame(Frame);
    CHECK(QueuedTextCount() == 0);
    const auto Frames = Kernel.Core().FramesThisSecond();
    Kernel.Renderer().FinalizeFrame(Frame);
    CHECK(Kernel.Core().FramesThisSecond() == Frames);
    CHECK(Frame.Finalized);
    CHECK_FALSE(Kernel.Renderer().RenderPreparedView(FirstView, Target, nullptr, Frame));
    std::string ResizeError;
    REQUIRE(Kernel.Core().SetWindowSize(100, 60, &ResizeError));
    CHECK_FALSE(Kernel.Renderer().HasCachedTris());
    const auto NextFrame = Kernel.Renderer().PrepareFrame(0.1);
    CHECK(Kernel.Objects().GetObject(1)->AnimTimeSeconds == doctest::Approx(0.2));
    CHECK(Kernel.Objects().GetObject(2)->AnimTimeSeconds == 0.0);
    CHECK_FALSE(NextFrame.Finalized);
}

TEST_CASE("Every DBPro camera draws its viewport and screen 2D stays in screen coordinates")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("camera-views", 80, 60));
    Kernel.ConfigureRuntimeCompatibility(dbc::RuntimeCompatibilityPolicy::Professional());
    REQUIRE(Kernel.Core().EnsureInitialized());
    std::string Error;
    REQUIRE_MESSAGE(Kernel.Core().SetWindowSize(80, 60, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().EnableBackdrop(&Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().SetBackdropColor(0xFF0000, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().MakeCamera(1, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().SetCameraView(1, 40, 0, 80, 30, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().SetBackdropColor(1, 0x0000FF, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().SetCurrentCamera(0, &Error), Error);
    Kernel.Draw().SetInk(0xFFFFFF);
    REQUIRE_MESSAGE(Kernel.Draw().DrawBox(64, 4, 72, 10, &Error), Error);

    const std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> Frame(Kernel.Renderer().CaptureScreen(),
                                                                            SDL_DestroySurface);
    REQUIRE(Frame != nullptr);
    const int Scale = Frame->w / 80;
    REQUIRE(Scale >= 1);
    const auto Pixel = [&](int X, int Y)
    {
        std::array<Uint8, 4> Value{};
        REQUIRE(SDL_ReadSurfacePixel(Frame.get(), X * Scale, Y * Scale, &Value[0], &Value[1], &Value[2], &Value[3]));
        return std::array<Uint8, 3>{Value[0], Value[1], Value[2]};
    };
    CHECK(Pixel(10, 50) == std::array<Uint8, 3>{255, 0, 0});
    CHECK(Pixel(50, 20) == std::array<Uint8, 3>{0, 0, 255});
    CHECK(Pixel(68, 7) == std::array<Uint8, 3>{255, 255, 255});
    CHECK(Kernel.Camera().CurrentCameraId() == 0);
}

TEST_CASE("Camera image targets are released when their cameras stop using them")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("camera-target-lifetime", 80, 60));
    REQUIRE(Kernel.Core().EnsureInitialized());
    std::string Error;
    REQUIRE_MESSAGE(Kernel.Camera().MakeCamera(1, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().MakeCamera(2, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().SetCameraToImage(1, 1, 16, 16, &Error), Error);
    REQUIRE_MESSAGE(Kernel.Camera().SetCameraToImage(2, 2, 16, 16, &Error), Error);
    REQUIRE(Kernel.Renderer().CameraImageTarget(1, 16, 16).Color != nullptr);
    REQUIRE(Kernel.Renderer().CameraImageTarget(2, 16, 16).Color != nullptr);

    SUBCASE("Deleting the camera")
    {
        REQUIRE_MESSAGE(Kernel.Camera().DeleteCamera(1, &Error), Error);
    }
    SUBCASE("Returning the camera to the screen")
    {
        REQUIRE_MESSAGE(Kernel.Camera().SetCameraToImage(1, 0, 0, 0, &Error), Error);
    }
    SUBCASE("Replacing the camera image with another size")
    {
        REQUIRE_MESSAGE(Kernel.Camera().SetCameraToImage(1, 1, 32, 16, &Error), Error);
    }
    CHECK_FALSE(Kernel.Renderer().ReleaseCameraImageTarget(1));
    CHECK(Kernel.Renderer().ReleaseCameraImageTarget(2));
}

TEST_CASE("Failed GPU submission consumes ownership without retry or cancellation")
{
    Submissions = 0;
    Cancellations = 0;
    auto* Handle = reinterpret_cast<SDL_GPUCommandBuffer*>(std::uintptr_t{1});
    const dbc::GpuCommandBuffer::Operations Calls{+[](SDL_GPUCommandBuffer*)
                                                  {
                                                      ++Submissions;
                                                      return false;
                                                  },
                                                  Cancel};
    {
        dbc::GpuCommandBuffer Commands(Handle, Calls);
        Commands.SetSwapchainAcquired();
        CHECK_FALSE(Commands.Submit());
        CHECK(Commands.Get() == nullptr);
        CHECK_FALSE(Commands.Submit());
    }
    CHECK(Submissions == 1);
    CHECK(Cancellations == 0);
}

TEST_CASE("Render view bounds reject overflow before SDL viewport conversion")
{
    const glm::mat4 Identity(1.0f);
    const dbc::RenderView Wide{
        Identity, Identity, Identity, {0, 0, 1, 1}, 1, 1, static_cast<Uint32>(std::numeric_limits<int>::max()), 1};
    REQUIRE(Wide.Valid());
    CHECK(Wide.PhysicalScissor().w == std::numeric_limits<int>::max());
    const dbc::RenderView Overflow{Identity, Identity, Identity, {std::numeric_limits<float>::max(), 0, 1, 1},
                                   1,        1,        160,      120};
    CHECK_FALSE(Overflow.Valid());
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("wide-view", 80, 60));
    REQUIRE(Kernel.Camera().SetCameraView(std::numeric_limits<int>::min(), 0, std::numeric_limits<int>::max(), 60));
    const auto CameraView = Kernel.Renderer().CameraView(160, 120);
    REQUIRE(CameraView.Valid());
    CHECK(CameraView.LogicalViewport.w > 4.0e9f);
    CHECK(CameraView.PhysicalScissor().w == 160);
}

TEST_CASE("GPU initialization failure releases partial state and permits retry")
{
    const char* Previous = SDL_GetHint(SDL_HINT_GPU_DRIVER);
    const std::optional<std::string> PreviousDriver = Previous ? std::optional<std::string>(Previous) : std::nullopt;

    struct HintCleanup
    {
        std::optional<std::string> Driver;

        void Restore() const
        {
            SDL_SetHintWithPriority(SDL_HINT_GPU_DRIVER, Driver ? Driver->c_str() : nullptr, SDL_HINT_OVERRIDE);
        }

        ~HintCleanup()
        {
            Restore();
        }
    } Hint{PreviousDriver};

    REQUIRE(SDL_InitSubSystem(SDL_INIT_VIDEO));

    struct VideoCleanup
    {
        ~VideoCleanup()
        {
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
        }
    } Video;

    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("initialization", 80, 60));
    REQUIRE(SDL_SetHintWithPriority(SDL_HINT_GPU_DRIVER, "opendbc-missing-driver", SDL_HINT_OVERRIDE));
    CHECK_FALSE(Kernel.Core().EnsureInitialized());
    CHECK_FALSE(Kernel.Core().Initialized());
    CHECK(Kernel.Core().Window() == nullptr);
    CHECK(Kernel.Gpu().GpuDevice() == nullptr);
    CHECK(Kernel.Gpu().Renderer() == nullptr);
    CHECK((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0);
    Hint.Restore();
    REQUIRE(Kernel.Core().EnsureInitialized());
    CHECK(Kernel.Gpu().GpuPipeline() != nullptr);
    REQUIRE(Kernel.Initialize("reinitialization", 80, 60));
    CHECK_FALSE(Kernel.Core().Initialized());
    CHECK(Kernel.Gpu().GpuDevice() == nullptr);
    REQUIRE(Kernel.Core().EnsureInitialized());
}

TEST_CASE("Shared model limb maps preserve Classic and Pro hierarchy numbering")
{
    const char* RootName = "Root";
    bool SyntheticRoot = false;
    SUBCASE("Named root") {}
    SUBCASE("Assimp dummy root")
    {
        RootName = "$dummy_root";
        SyntheticRoot = true;
    }
    SUBCASE("Assimp dummy node")
    {
        RootName = "$dummy_node";
        SyntheticRoot = true;
    }

    aiScene Scene;
    Scene.mRootNode = new aiNode(RootName);
    aiNode* Root = Scene.mRootNode;
    Root->mNumChildren = 2;
    Root->mChildren = new aiNode*[2]{new aiNode("Arm"), new aiNode("Leg")};
    for (unsigned int Child = 0; Child < Root->mNumChildren; ++Child)
        Root->mChildren[Child]->mParent = Root;
    aiNode* Arm = Root->mChildren[0];
    Arm->mNumChildren = 1;
    Arm->mChildren = new aiNode*[1]{new aiNode("Hand")};
    Arm->mChildren[0]->mParent = Arm;

    dbc::Object3D Pro;
    dbc::BuildImportedLimbMap(&Scene, Pro, dbc::RuntimeCompatibilityPolicy::Professional());
    REQUIRE(Pro.LimbNodes.size() == 4);
    CHECK(Pro.LimbNodes[0] == Root);
    CHECK(Pro.LimbNodes[1] == Arm);
    CHECK(Pro.LimbNodes[2] == Arm->mChildren[0]);
    CHECK(Pro.LimbNodes[3] == Root->mChildren[1]);
    CHECK(Pro.CompatibilityRootNode == nullptr);
    CHECK(Pro.CompatibilitySkippedRootNode == nullptr);

    dbc::Object3D Classic;
    dbc::BuildImportedLimbMap(&Scene, Classic, dbc::RuntimeCompatibilityPolicy::Classic());
    REQUIRE(Classic.LimbNodes.size() == (SyntheticRoot ? 4 : 5));
    REQUIRE(Classic.CompatibilityRootNode != nullptr);
    CHECK(Classic.LimbNodes[0] == Classic.CompatibilityRootNode.get());
    CHECK(Classic.LimbNodes[0]->mName.length == 0);
    CHECK(Classic.CompatibilitySkippedRootNode == (SyntheticRoot ? Root : nullptr));
    const std::size_t Offset = SyntheticRoot ? 0 : 1;
    if (!SyntheticRoot)
        CHECK(Classic.LimbNodes[1] == Root);
    for (std::size_t Index = 1; Index < Pro.LimbNodes.size(); ++Index)
        CHECK(Classic.LimbNodes[Index + Offset] == Pro.LimbNodes[Index]);
    for (std::size_t Index = 0; Index < Classic.LimbNodes.size(); ++Index)
        CHECK(Classic.LimbIndexByNode.at(Classic.LimbNodes[Index]) == static_cast<int>(Index));
}

TEST_CASE("Lazy pipeline cache deduplicates keys and EnsureStencilPipelines preserves resources")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("lazy-pipelines", 80, 60));
    REQUIRE(Kernel.Core().EnsureInitialized());
    CHECK(Kernel.Gpu().Renderer() == nullptr);
    const auto& Caps = Kernel.Gpu().Capabilities();
    CHECK((Caps.IsMetalDriver || Caps.IsVulkanDriver));

    const std::size_t StartupCount = Kernel.Gpu().CachedPipelineCount();
    CHECK(StartupCount >= 4);
    CHECK(StartupCount <= 16);

    dbc::PipelineKey Key{};
    Key.Shader = dbc::PipelineShader::TriSimpleOpaque;
    Key.Wireframe = true;
    SDL_GPUGraphicsPipeline* First = Kernel.Gpu().GetPipeline(Key);
    REQUIRE(First != nullptr);
    CHECK(Kernel.Gpu().GetPipeline(Key) == First);
    CHECK(Kernel.Gpu().CachedPipelineCount() == StartupCount + 1);

    SDL_GPUGraphicsPipeline* const SavedMain = Kernel.Gpu().GpuPipeline();
    SDL_GPUTexture* const SavedWhite = Kernel.Gpu().WhiteGpuTexture();
    const std::size_t BeforeStencil = Kernel.Gpu().CachedPipelineCount();
    if (Kernel.Gpu().SupportsStencil())
    {
        REQUIRE(Kernel.Gpu().EnsureStencilPipelines());
        CHECK(Kernel.Gpu().GpuPipeline() == SavedMain);
        CHECK(Kernel.Gpu().WhiteGpuTexture() == SavedWhite);
        CHECK(Kernel.Gpu().CachedPipelineCount() <= BeforeStencil + 5);
    }
}

TEST_CASE("Transient depth target is default and storable fallback is allocated on demand")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("transient-depth", 80, 60));
    REQUIRE(Kernel.Core().EnsureInitialized());

    REQUIRE(Kernel.Gpu().EnsureGpuDepthTarget(160, 120, 0, false));
    SDL_GPUTexture* TransientDepth = Kernel.Gpu().GpuDepthTextureForPass(0, false);
    REQUIRE(TransientDepth != nullptr);

    if (Kernel.Gpu().Capabilities().TransientTextures)
    {
        CHECK(Kernel.Gpu().IsTransientDepthTexture(0));
        CHECK(SDL_GetGPUTextureTransientBackingCount(TransientDepth) >= 1u);
        REQUIRE(Kernel.Gpu().EnsureGpuDepthTarget(160, 120, 0, true));
        SDL_GPUTexture* StorableDepth = Kernel.Gpu().GpuDepthTextureForPass(0, true);
        REQUIRE(StorableDepth != nullptr);
        CHECK(StorableDepth != TransientDepth);
        CHECK(SDL_GetGPUTextureTransientBackingCount(StorableDepth) == 0u);
        CHECK(Kernel.Gpu().ResolveDepthTargetForPass(TransientDepth, 160, 120, true) == StorableDepth);
        CHECK(Kernel.Gpu().ResolveDepthTargetForPass(TransientDepth, 160, 120, false) == TransientDepth);
    }
}

TEST_CASE("Opaque no-discard shader preserves 1-bit alpha cutout and PaintImage transparency")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("opaque-cutout-parity", 64, 64));
    Kernel.ConfigureRuntimeCompatibility(dbc::RuntimeCompatibilityPolicy::Professional());
    REQUIRE(Kernel.Core().EnsureInitialized());
    REQUIRE(Kernel.Core().SetWindowSize(64, 64));
    Kernel.Camera().SetAutoCamOff();
    REQUIRE(Kernel.Camera().PositionCamera(0.0f, 0.0f, -3.0f));
    REQUIRE(Kernel.Camera().PointCamera(0.0f, 0.0f, 0.0f));
    REQUIRE(Kernel.Camera().SetBackdropColor(0xFF0000));

    auto MakeSolidSurface = [](Uint8 R, Uint8 G, Uint8 B, Uint8 A)
    {
        SDL_Surface* Surface = SDL_CreateSurface(16, 16, SDL_PIXELFORMAT_RGBA32);
        REQUIRE(Surface != nullptr);
        for (int Y = 0; Y < 16; ++Y)
        {
            auto* Row = static_cast<Uint8*>(Surface->pixels) + static_cast<std::size_t>(Y) * Surface->pitch;
            for (int X = 0; X < 16; ++X)
            {
                Row[X * 4 + 0] = R;
                Row[X * 4 + 1] = G;
                Row[X * 4 + 2] = B;
                Row[X * 4 + 3] = A;
            }
        }
        return Surface;
    };

    SDL_Surface* OpaqueSurface = MakeSolidSurface(0, 255, 0, 255);
    REQUIRE(Kernel.ImageStoreRef().StoreImageFromSurface(1, OpaqueSurface));
    SDL_DestroySurface(OpaqueSurface);

    SDL_Surface* CutoutSurface = MakeSolidSurface(0, 255, 0, 255);
    for (int Y = 4; Y < 12; ++Y)
    {
        auto* Row = static_cast<Uint8*>(CutoutSurface->pixels) + static_cast<std::size_t>(Y) * CutoutSurface->pitch;
        for (int X = 4; X < 12; ++X)
            Row[X * 4 + 3] = 0;
    }
    REQUIRE(Kernel.ImageStoreRef().StoreImageFromSurface(2, CutoutSurface));
    SDL_DestroySurface(CutoutSurface);

    REQUIRE(Kernel.Objects().MakeObjectPlain(1, 2.5f, 2.5f));
    REQUIRE(Kernel.Objects().SetObjectLight(1, 0));
    Kernel.Objects().TextureObject(1, 1);

    const auto SampleCenter = [&]()
    {
        Kernel.Renderer().RenderScene();
        SDL_Surface* Frame = Kernel.Renderer().ReadLastHeadlessFrame();
        REQUIRE(Frame != nullptr);
        Uint8 R = 0, G = 0, B = 0, A = 0;
        REQUIRE(SDL_ReadSurfacePixel(Frame, Frame->w / 2, Frame->h / 2, &R, &G, &B, &A));
        SDL_DestroySurface(Frame);
        return std::array<Uint8, 4>{R, G, B, A};
    };

    // Fully opaque image covers the red backdrop with green.
    const auto OpaquePixel = SampleCenter();
    CHECK(OpaquePixel[0] < 20);
    CHECK(OpaquePixel[1] > 200);

    // 1-bit alpha cutout discards the center hole so the red backdrop shows through.
    Kernel.Objects().TextureObject(1, 2);
    const auto CutoutPixel = SampleCenter();
    CHECK(CutoutPixel[0] > 200);
    CHECK(CutoutPixel[1] < 20);

    // Painting alpha=0 onto image 1 refreshes HasAlpha so it no longer uses the no-discard shader.
    Kernel.Objects().TextureObject(1, 1);
    SDL_Surface* HoleSurface = MakeSolidSurface(0, 0, 0, 0);
    REQUIRE(Kernel.ImageStoreRef().PaintImage(1, HoleSurface, SDL_Rect{4, 4, 8, 8}));
    SDL_DestroySurface(HoleSurface);
    Kernel.Renderer().InvalidateTriCache();
    const auto PaintedPixel = SampleCenter();
    CHECK(PaintedPixel[0] > 200);
    CHECK(PaintedPixel[1] < 20);
}

TEST_CASE("Single-command-buffer final gamma transform and dynamic upload ring retire cleanly")
{
    dbc::EngineKernel Kernel;
    REQUIRE(Kernel.Initialize("gamma-and-timing", 64, 64));
    REQUIRE(Kernel.Core().EnsureInitialized());
    REQUIRE(Kernel.Core().SetWindowSize(64, 64));
    Kernel.Camera().SetAutoCamOff();
    REQUIRE(Kernel.Camera().PositionCamera(0.0f, 0.0f, -4.0f));
    REQUIRE(Kernel.Camera().SetBackdropColor(0x808080));
    Kernel.Renderer().SetGamma(128, 255, 64);

    Kernel.Objects().MakeObjectCube(1, 1.0f);
    Kernel.Objects().PositionObject(1, 0.0f, 0.0f, 0.0f);

    for (int Frame = 0; Frame < 6; ++Frame)
    {
        Kernel.Objects().RotateObject(1, 0.0f, static_cast<float>(Frame * 15), 0.0f);
        Kernel.Renderer().RenderScene();
    }

    CHECK(Kernel.Gpu().Renderer() == nullptr);
    const dbc::RendererFrameStats Stats = Kernel.Renderer().LastFrameStats();
    CHECK(Stats.PipelineBinds >= 1);
    CHECK(Stats.RenderPasses >= 1);
    if (Kernel.Gpu().Capabilities().PersistentMappedBuffers)
        CHECK(Stats.CopyPasses == 0);

    // Wait for all in-flight timed frames to finish and drain their GPU timings.
    Kernel.Gpu().WaitForInFlightFrames(1);
    REQUIRE(SDL_WaitForGPUIdle(Kernel.Gpu().GpuDevice()));
    while (const auto GpuMs = Kernel.Gpu().PollFrameGpuTimeMs())
        Kernel.Renderer().RecordGpuTiming(*GpuMs, Kernel.Gpu().LastPassTimings());
    if (Kernel.Gpu().Capabilities().CommandBufferTiming)
    {
        CHECK(Kernel.Renderer().GpuTimingSamples() > 0);
        CHECK(Kernel.Renderer().MeanGpuMilliseconds() > 0.0);
    }

    SDL_Surface* Surface = Kernel.Renderer().ReadLastHeadlessFrame();
    REQUIRE(Surface != nullptr);
    Uint8 R = 0, G = 0, B = 0, A = 0;
    REQUIRE(SDL_ReadSurfacePixel(Surface, 2, 2, &R, &G, &B, &A));
    CHECK(R == doctest::Approx(64).epsilon(0.05));
    CHECK(G == doctest::Approx(128).epsilon(0.05));
    CHECK(B == doctest::Approx(32).epsilon(0.05));
    SDL_DestroySurface(Surface);
}

TEST_CASE("RenderView stereo eye positions participate in equality and normalized frustum culling")
{
    const glm::mat4 Identity(1.0f);
    const glm::mat4 Projection = glm::perspectiveLH_ZO(glm::radians(60.0f), 4.0f / 3.0f, 0.5f, 100.0f);
    dbc::RenderView Mono{Identity, Projection, Projection, SDL_FRect{0, 0, 80, 60}, 80, 60, 80, 60};
    dbc::RenderView Stereo = Mono;
    Stereo.StereoEyePositions = std::array<glm::vec3, 2>{glm::vec3(-0.032f, 0.0f, 0.0f), glm::vec3(0.032f, 0.0f, 0.0f)};
    CHECK_FALSE(Mono == Stereo);
    CHECK(Stereo.ContainsSphere(glm::vec3(0.0f, 0.0f, 5.0f), 0.5f));
    CHECK_FALSE(Stereo.ContainsSphere(glm::vec3(0.0f, 0.0f, 200.0f), 0.5f));
}
