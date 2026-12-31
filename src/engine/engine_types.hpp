#pragma once

// Shared struct and type definitions for the engine.
// Split from the former monolithic engine_state.hpp.

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_gpu.h>

#if __has_include(<SDL3_ttf/SDL_ttf.h>)
#include <SDL3_ttf/SDL_ttf.h>
#elif __has_include(<SDL_ttf.h>)
#include <SDL_ttf.h>
#endif

#include <assimp/Importer.hpp>
#include <assimp/scene.h>

namespace dbc
{

    // -----------------------------------------------------------------------
    // Math primitives
    // -----------------------------------------------------------------------

    struct Vec3
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
    };

    struct Mat3
    {
        float M[3][3]{
            {1.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f},
            {0.0f, 0.0f, 1.0f},
        };
    };

    // -----------------------------------------------------------------------
    // Collision
    // -----------------------------------------------------------------------

    enum class CollisionShape
    {
        Sphere,
        Aabb,
        Polygon,
    };

    struct AABB
    {
        float MinX = 0.0f, MinY = 0.0f, MinZ = 0.0f;
        float MaxX = 0.0f, MaxY = 0.0f, MaxZ = 0.0f;
    };

    struct SpatialHash
    {
        float CellSize = 100.0f;
        std::unordered_map<int64_t, std::vector<int>> Cells;
    };

    // -----------------------------------------------------------------------
    // Image / texture
    // -----------------------------------------------------------------------

    struct Image
    {
        SDL_Texture* Texture = nullptr;
        SDL_Texture* ColorKeyTexture = nullptr;
        SDL_GPUTexture* GpuTexture = nullptr;
        SDL_GPUTexture* GpuColorKeyTexture = nullptr;
        SDL_Surface* Surface = nullptr; // retained for memblock readback
        int Width = 0;
        int Height = 0;
        bool HasAlpha = false;
        bool HasPartialAlpha = false;
        std::string SourcePath{};
        int DivideTextureSize = 0;
    };

    struct OverlayImageBlit
    {
        int ImageId = 0;
        float X = 0.0f;
        float Y = 0.0f;
        bool TransparentBlack = false;
    };

    struct ParticleInstance
    {
        Vec3 Position{};
        Vec3 Velocity{};
        Vec3 InitialPosition{};
        Vec3 InitialVelocity{};
        SDL_FColor Diffuse{1.0f, 1.0f, 1.0f, 1.0f};
        float BirthTime = 0.0f;
        float Fade = 1.0f;
        bool Spark = false;
    };

    // A stream sprays from a point under gravity. Fire and snow fill a box instead.
    enum class ParticleKind
    {
        Stream,
        Fire,
        Snow
    };

    struct ParticleEmitter
    {
        ParticleKind Kind = ParticleKind::Stream;
        // Fire and snow: the box's sides, in units of Radius.
        Vec3 Volume{};
        int ImageId = 0;
        int FlushSize = 1;
        float Radius = 1.0f;
        float PosX = 0.0f;
        float PosY = 0.0f;
        float PosZ = 0.0f;
        float RotX = 0.0f;
        float RotY = 0.0f;
        float RotZ = 0.0f;
        Vec3 EmissionPosition{};
        SDL_FColor EmissionColor{1.0f, 1.0f, 1.0f, 1.0f};
        float SecondsPerFrame = 0.005f;
        int EmissionsPerFrame = 4;
        float EmissionVelocity = 4.0f;
        float Gravity = 5.0f;
        int LifePercent = 100;
        int FloorEnabled = 1;
        float Chaos = 0.0f;
        bool Visible = true;
        bool Ghost = true;
        int GhostMode = -1;
        float GhostPercentage = -1.0f;
        float SimulationTime = 0.0f;
        uint32_t RandomState = 1;
        std::vector<ParticleInstance> Particles;
    };

    // -----------------------------------------------------------------------
    // Matrix (terrain)
    // -----------------------------------------------------------------------

    struct Matrix
    {
        float Width = 0.0f;
        float Depth = 0.0f;
        int SegX = 0;
        int SegZ = 0;
        float PosX = 0.0f;
        float PosY = 0.0f;
        float PosZ = 0.0f;

        int ImageId = 0;
        bool OwnsImage = false;
        int TilesX = 1;
        int TilesY = 1;

        std::vector<float> Heights;
        std::vector<int> Tiles;
        // Per-vertex normals (3 floats per vertex: nx, ny, nz). Empty = auto-compute.
        std::vector<float> Normals;
        bool Wireframe = true;
        bool Transparency = false;
        bool Cull = true;
        bool Filter = true;
        bool Light = true;
        bool Fog = true;
        bool Ambient = true;
        bool Ghost = false;
        int GhostMode = 0;
        bool RenderAfterObjects = false;
        int TextureMode = 0; // 0=wrap, 1=mirror, 2=clamp
        int MipMode = 2;     // 0=default linear, 1=point, 2=linear
        float TrimX = 0.0f;
        float TrimY = 0.0f;

        // Terrain extensions (DBPro)
        bool IsTerrain = false;
        float HeightScale = 1.0f;
        // Changes whenever terrain geometry (heights, size, tiling, position) changes; unique across terrains.
        uint64_t Revision = 0;
        // SET TERRAIN LAYERS: the images of the low ground, the mid ground, the steep ground and the heights,
        // blended by altitude and slope instead of the one image. All zero without layers.
        std::array<int, 4> LayerImages{};
        float LayerTiles = 16.0f;
        // SET TERRAIN LAYER RANGE: where the mid ground and the heights begin, in units above the terrain's
        // position, and the slope in degrees where the steep ground shows.
        float LayerMidHeight = 12.0f;
        float LayerHighHeight = 70.0f;
        float LayerSlope = 35.0f;
    };

    // -----------------------------------------------------------------------
    // Mesh / Limb / Animation / Object3D
    // -----------------------------------------------------------------------

    struct BoneInfluence
    {
        std::array<int, 4> Indices{-1, -1, -1, -1};
        std::array<float, 4> Weights{};
    };

    // The geometry of a mesh: what objects, limbs and stored meshes share until one of them edits it.
    struct MeshGeometry
    {
        std::vector<Vec3> Vertices;
        std::vector<Vec3> Normals;
        std::vector<SDL_FPoint> Uvs;
        std::unordered_map<int, std::vector<SDL_FPoint>> UvStages;
        std::vector<uint32_t> DiffuseColors;
        std::vector<uint32_t> Indices;
        aiMatrix4x4 BindTransform;
        std::vector<BoneInfluence> BoneInfluences;
        std::vector<const aiNode*> BoneNodes;
        std::vector<aiMatrix4x4> BoneOffsets;
        // Changes with every edit and differs between any two geometries, so it identifies these contents.
        uint64_t Revision = 0;
    };

    // A limb's record: its geometry, shared by copies until one edits it, and the state that belongs to the
    // object that owns the record.
    struct Mesh
    {
        int TextureImageId = 0;
        std::unordered_map<int, int> TextureStageImageIds;
        std::unordered_map<int, int> TextureStageAddressModes;
        std::unordered_map<int, int> TextureStageMipModes;
        std::unordered_map<int, int> TextureStageBlendModes;
        std::unordered_map<int, int> TextureStageCoordinateModes;
        std::unordered_map<int, bool> TextureStageCubeModes;
        // When UvStages[1] is the base coordinates times this, GPU meshes can draw stage 1 without them (0: it is not).
        std::array<float, 2> Stage1UvScale{};
        int BuiltInEffect = 0; // 1 = bump, 2 = cartoon, 3 = rainbow
        int EffectId = -1;
        int SourceMeshIndex = -1;
        bool Visible = true;
        bool Excluded = false; // EXCLUDE LIMB
        bool TextureUsesMaterialColor = false;
        SDL_FColor MaterialColor{1.0f, 1.0f, 1.0f, 1.0f};
        SDL_FColor LimbTint{1.0f, 1.0f, 1.0f, 1.0f}; // COLOR LIMB
        float LimbRotX = 0.0f;
        float LimbRotY = 0.0f;
        float LimbRotZ = 0.0f;
        float LimbOffX = 0.0f;
        float LimbOffY = 0.0f;
        float LimbOffZ = 0.0f;
        float LimbScaleX = 1.0f;
        float LimbScaleY = 1.0f;
        float LimbScaleZ = 1.0f;
        // ADD LOD TO OBJECT: what the current view draws instead. Collision and queries keep the record's geometry.
        std::shared_ptr<const MeshGeometry> LodGeometry;

        [[nodiscard]] const MeshGeometry& Geometry() const
        {
            return *Geometry_;
        }

        [[nodiscard]] const MeshGeometry& DrawGeometry() const
        {
            return LodGeometry ? *LodGeometry : *Geometry_;
        }

        [[nodiscard]] std::shared_ptr<const MeshGeometry> SharedDrawGeometry() const
        {
            return LodGeometry ? LodGeometry : Geometry_;
        }

        // The geometry to change, detached first when another record shares it; its revision changes. A
        // reference taken earlier from Geometry() may then name the previous, still shared geometry.
        MeshGeometry& EditGeometry();

        [[nodiscard]] bool SharesGeometryWith(const Mesh& Other) const
        {
            return Geometry_ == Other.Geometry_;
        }

        // Keeps the geometry alive for a draw that outlives this record's next edit.
        [[nodiscard]] std::shared_ptr<const MeshGeometry> SharedGeometry() const
        {
            return Geometry_;
        }

        // Takes a geometry other records hold, shared until one of them edits it.
        void ShareGeometry(std::shared_ptr<const MeshGeometry> Geometry)
        {
            // EditGeometry copies any geometry another record also holds, so sharing never lets one record change
            // another's.
            Geometry_ = std::const_pointer_cast<MeshGeometry>(std::move(Geometry));
        }

      private:
        std::shared_ptr<MeshGeometry> Geometry_ = EmptyGeometry();

        [[nodiscard]] static const std::shared_ptr<MeshGeometry>& EmptyGeometry();
    };

    inline const std::shared_ptr<MeshGeometry>& Mesh::EmptyGeometry()
    {
        // Held here as well, so a record that starts from it detaches before its first edit.
        static const std::shared_ptr<MeshGeometry> Empty = std::make_shared<MeshGeometry>();
        return Empty;
    }

    inline MeshGeometry& Mesh::EditGeometry()
    {
        static std::atomic<uint64_t> LastRevision{0};
        if (Geometry_.use_count() != 1)
            Geometry_ = std::make_shared<MeshGeometry>(*Geometry_);
        Geometry_->Revision = ++LastRevision;
        return *Geometry_;
    }

    struct LimbTransform
    {
        float RotX = 0.0f;
        float RotY = 0.0f;
        float RotZ = 0.0f;
        float OffX = 0.0f;
        float OffY = 0.0f;
        float OffZ = 0.0f;
        float ScaleX = 1.0f;
        float ScaleY = 1.0f;
        float ScaleZ = 1.0f;
        bool Hidden = false;
        int ParentLimb = -1; // LINK LIMB: -1 = root (default)
    };

    struct ObjectKeyframe
    {
        std::vector<LimbTransform> Limbs;
    };

    struct AnimationClip
    {
        int StartFrame = 0;
        int EndFrame = 0;
        double DurationTicks = 0.0;
        double TicksPerSecond = 25.0;
        std::unordered_map<std::string, const aiNodeAnim*> Channels;
    };

    // ADD LOD TO OBJECT: past this distance from the camera, each mesh draws the geometry at its index.
    struct ObjectLod
    {
        float Distance = 0.0f;
        std::vector<std::shared_ptr<const MeshGeometry>> Geometries;
    };

    struct Object3D
    {
        std::vector<Mesh> Meshes;
        std::array<ObjectLod, 2> Lods;
        // ADD MEMBLOCK TO OBJECT: bytes that travel with the object, through SAVE OBJECT too.
        std::vector<uint8_t> CustomData;
        float PosX = 0.0f;
        float PosY = 0.0f;
        float PosZ = 0.0f;
        float RotX = 0.0f;
        float RotY = 0.0f;
        float RotZ = 0.0f;
        float ScaleX = 1.0f;
        float ScaleY = 1.0f;
        float ScaleZ = 1.0f;
        float TintR = 1.0f;
        float TintG = 1.0f;
        float TintB = 1.0f;
        float Alpha = 1.0f;
        float FadeNormalScale = 1.0f; // FADE OBJECT: multiplies normals (0=ambient only, 1=normal, 2=2x bright)
        float TexScrollU = 0.0f;
        float TexScrollV = 0.0f;
        float Speed = 0.0f;
        int Frame = 0;
        int Interpolation = 0;
        int TextureImageId = 0;
        int EffectId = 0;
        std::shared_ptr<SDL_GPUTexture> CubeGpuTexture{};
        // Mip levels of the cube, what the Blinn-Phong path blurs its reflection with.
        Uint32 CubeLevels = 1;
        bool Playing = false;
        bool Looping = false;
        bool HasPlayRange = false;
        int PlayStartFrame = 0;
        int PlayEndFrame = 0;
        bool LockToScreen = false;
        bool Ghosted = false;
        int GhostMode = 0; // 0 = additive (SRC_ALPHA/ONE), 1 = alpha blend
        bool CollisionEnabled = true;
        CollisionShape CollisionShapeValue = CollisionShape::Sphere;
        AABB CollisionAabb{};
        bool CollisionAabbExplicit = false;
        bool CollisionBoxRotates = false;
        bool Visible = true;
        // EXCLUDE OBJECT: out of every render list, while HIDE OBJECT's state stays its own.
        bool Excluded = false;
        // SET OBJECT MASK: the cameras that draw it, one bit per camera from camera zero.
        uint32_t CameraMask = 0xFFFFFFFFu;
        // SET OBJECT FOV, in degrees; zero takes the camera's.
        float ViewFov = 0.0f;
        // ENABLE OBJECT ZBIAS, in the units of the [0, 1] depth buffer.
        bool DepthBiased = false;
        float DepthBiasSlope = 0.0f;
        float DepthBiasConstant = 0.0f;
        bool Wireframe = false;
        bool TransparentBlack = false;
        int TransparencyMode = -1;
        bool Cull = true;
        bool ZdepthDisabled = false;
        bool DepthTest = true;
        bool DepthWrite = true;
        bool DrawBounds = false;
        bool BoundsBoxOnly = false;
        bool AlphaMapping = false;
        float AlphaMappingAlpha = 1.0f;
        bool UseLighting = true;
        bool UseFog = true;
        bool UseAmbient = true;
        bool TextureFilter = true;
        bool ReflectionShading = false;
        bool ShadowShading = false;
        bool ShadowConfigured = false;
        int ShadowMeshId = 0;
        float ShadowRange = 2000.0f;
        bool ShadowUseShader = false;
        std::vector<Mesh> ShadowMeshes;
        float TexScaleU = 1.0f;
        float TexScaleV = 1.0f;
        bool ApplyPivot = false;
        bool UseZyxRotation = false; // SET OBJECT ROTATION ZYX (default = XYZ)
        Mat3 PivotMatrix{};
        int GluedTargetObject = -1;
        int GluedTargetLimb = 0;
        int GlueMode = 0;
        // Imported scenes are never modified after loading, so clones share them with their source.
        std::shared_ptr<const Assimp::Importer> ImporterValue;
        const aiScene* AssimpScene = nullptr;
        std::string ModelStructureSignature;
        std::shared_ptr<const aiNode> CompatibilityRootNode;
        const aiNode* CompatibilitySkippedRootNode = nullptr;
        std::vector<std::shared_ptr<const Assimp::Importer>> AnimationImporters;
        std::unordered_map<unsigned int, const aiNode*> MeshNodeByIndex;
        aiMatrix4x4 RootInverseTransform;
        std::vector<const aiNode*> LimbNodes;
        std::unordered_map<const aiNode*, int> LimbIndexByNode;
        std::vector<LimbTransform> LimbTransforms;
        std::unordered_map<std::string, const aiNodeAnim*> AnimChannelByNode;
        std::vector<AnimationClip> AnimationClips;
        std::map<int, ObjectKeyframe> ObjectKeyframes;
        bool ImportedAnimationEnabled = true;
        int ActiveAnimationClip = 0;
        double ActiveAnimDurationTicks = 0.0;
        double ActiveAnimTicksPerSec = 25.0;
        double AnimTimeSeconds = 0.0;
        int AnimIndex = 0;

        // Material properties (DBPro)
        uint32_t DiffuseColor = 0xFFFFFFFF;
        uint32_t AmbientColor = 0xFFFFFFFF;
        uint32_t SpecularColor = 0x00000000;
        uint32_t EmissiveColor = 0x00000000;
        float SpecularPower = 10.0f;

        // Per-object bounding sphere radius in local-space (from origin, unscaled).
        // Historical collision/object-size state; user commands may override it.
        float BoundingRadius = -1.0f;

        // Geometry-derived local-space radius used only for render visibility.
        // -1.0f = not yet computed from the current meshes.
        float RenderBoundingRadius = -1.0f;

        // Dirty flag — set whenever pos/rot/scale changes.
        // Cleared by the renderer after processing.
        mutable bool TransformDirty = true;

        // Cached node-global transforms for the animation skeleton.
        // Invalidated when time_ticks or active_animation_clip changes.
        mutable double CachedAnimTicks = std::numeric_limits<double>::quiet_NaN();
        mutable int CachedAnimClip = -1;
        mutable std::unordered_map<const aiNode*, aiMatrix4x4> CachedNodeGlobals;
    };

    struct AssimpImportResult
    {
        std::unique_ptr<Assimp::Importer> ImporterValue;
        const aiScene* Scene = nullptr;
        uint64_t TriangleCount = 0;
    };

    // -----------------------------------------------------------------------
    // Light
    // -----------------------------------------------------------------------

    struct Light3D
    {
        int Type = 3;
        bool Visible = true;
        float PosX = 0.0f;
        float PosY = 0.0f;
        float PosZ = 0.0f;
        float RotX = 0.0f;
        float RotY = 0.0f;
        float RotZ = 0.0f;
        float DirX = 0.0f;
        float DirY = -1.0f;
        float DirZ = 1.0f;
        float Range = 1000.0f;
        int Color = 0x00FFFFFF;
        float SpotInner = 30.0f;
        float SpotOuter = 60.0f;
    };

    // -----------------------------------------------------------------------
    // Text / font
    // -----------------------------------------------------------------------

    struct TextFontRequest
    {
        std::string FontName = "Arial";
        int Size = 16;
        int Style = TTF_STYLE_NORMAL;
        bool Opaque = false;
    };

    struct TextFontResolved
    {
        std::string SourceName{};
        std::string FamilyName{};
        bool UsingFallback = false;
    };

    struct TextGlyph
    {
        float U0 = 0.0f;
        float V0 = 0.0f;
        float U1 = 0.0f;
        float V1 = 0.0f;
        int Width = 0;
        int Height = 0;
        int Minx = 0;
        int Maxx = 0;
        int Miny = 0;
        int Maxy = 0;
        int Advance = 0;
    };

    struct TextAtlas
    {
        SDL_Surface* Surface = nullptr;
        SDL_GPUTexture* GpuTexture = nullptr;
        int Width = 1024;
        int Height = 1024;
        int NextX = 1;
        int NextY = 1;
        int RowH = 0;
        bool Dirty = false;
        SDL_Rect DirtyRect{0, 0, 0, 0};
        std::unordered_map<std::string, TextGlyph> Glyphs;
    };

    struct DebugTextLine
    {
        float X = 0.0f;
        float Y = 0.0f;
        std::string Value;
        int Color = 0x00FFFFFF;
        TextFontRequest Request{};
    };

    // -----------------------------------------------------------------------
    // 2D primitives
    // -----------------------------------------------------------------------

    enum class Primitive2DType
    {
        Dot,
        Line,
        Box,
        Circle,
        Ellipse,
    };

    struct Primitive2D
    {
        Primitive2DType Type = Primitive2DType::Dot;
        int X1 = 0;
        int Y1 = 0;
        int X2 = 0;
        int Y2 = 0;
        int Color = 0x00FFFFFF;
        // Filled boxes may shade each corner (DBPro BOX): top-left, top-right, bottom-right, bottom-left.
        int CornerColors[4] = {0x00FFFFFF, 0x00FFFFFF, 0x00FFFFFF, 0x00FFFFFF};
    };

    // -----------------------------------------------------------------------
    // GPU render types
    // -----------------------------------------------------------------------

    // Per-surface rendering choices set by SET OBJECT / SET MATRIX: they select the pipeline,
    // the sampler and the fog/ambient uniforms of the batch that carries the surface.
    struct SurfaceStyle
    {
        bool Wireframe = false;
        bool Fog = true;
        bool BlackFog = false;
        bool Ambient = true;
        bool Filter = true;
        std::array<int, 8> TextureBlendModes{4, 0, 0, 0, 0, 0, 0, 0};
        std::array<int, 8> TextureAddressModes{};
        std::array<int, 8> TextureMipModes{2, 2, 2, 2, 2, 2, 2, 2};
        std::array<bool, 8> TextureCubeModes{};
        int BuiltInEffect = 0;
        int EffectId = 0;
        uint32_t DiffuseColor = 0xFFFFFFFF;
        uint32_t AmbientColor = 0xFFFFFFFF;
        uint32_t SpecularColor = 0x00000000;
        uint32_t EmissiveColor = 0x00000000;
        float SpecularPower = 10.0f;
        float AlphaTestThreshold = 0.0f;
        float AlphaOverride = -1.0f;
        bool ReflectionSurface = false;
        bool ReflectionPass = false;
        bool ReflectionOverlay = false;
        bool Backdrop = false;
        bool ShadowOverlay = false;
        // Blinn-Phong path (BuiltInEffect 4): the mip levels of the cube it reflects.
        float CubeLevels = 0.0f;
        // GPU meshes: what stage 1 multiplies the base coordinates by (0: stage 1 has its own).
        std::array<float, 2> Stage1UvScale{};
        // Terrain layers (BuiltInEffect 5): the base height, the two heights and their blend width in
        // LayerHeights; the slope's range as 1 - cos, then the tiling, in LayerSlope.
        std::array<float, 4> LayerHeights{};
        std::array<float, 4> LayerSlope{};

        [[nodiscard]] bool IsSimpleSingleStage() const
        {
            if (EffectId != 0 || BuiltInEffect != 0 || Stage1UvScale[0] != 0.0f || TextureBlendModes[0] != 4 ||
                TextureCubeModes[0])
                return false;
            for (std::size_t Stage = 1; Stage < TextureBlendModes.size(); ++Stage)
            {
                if (TextureBlendModes[Stage] == 1)
                    break;
                if (TextureBlendModes[Stage] != 0)
                    return false;
            }
            return true;
        }

        bool operator==(const SurfaceStyle& Other) const
        {
            return Wireframe == Other.Wireframe && Fog == Other.Fog && BlackFog == Other.BlackFog &&
                   Ambient == Other.Ambient && Filter == Other.Filter && TextureBlendModes == Other.TextureBlendModes &&
                   TextureAddressModes == Other.TextureAddressModes && TextureMipModes == Other.TextureMipModes &&
                   TextureCubeModes == Other.TextureCubeModes && BuiltInEffect == Other.BuiltInEffect &&
                   EffectId == Other.EffectId && ReflectionSurface == Other.ReflectionSurface &&
                   ReflectionPass == Other.ReflectionPass && ReflectionOverlay == Other.ReflectionOverlay &&
                   Backdrop == Other.Backdrop && ShadowOverlay == Other.ShadowOverlay &&
                   CubeLevels == Other.CubeLevels && Stage1UvScale == Other.Stage1UvScale &&
                   LayerHeights == Other.LayerHeights && LayerSlope == Other.LayerSlope;
        }
    };

    struct Triangle
    {
        SDL_GPUTexture* GpuTexture = nullptr;
        float Depth = 0.0f;
        // DrawStateHash, recorded when the triangle is built so ordering never reads its state back.
        uint32_t StateHash = 0;
        bool Transparent = false;
        bool AlphaDepthWrite = false;
        bool Additive = false;
        bool VeryEarly = false;
        int MatrixGhostMode = -1;
        bool DepthTest = true;
        bool DepthWrite = true;
        int RenderPriority = 0;
        // SET GLOBAL OBJECT CREATION: an opaque object triangle sorted by ObjectOrder instead of its depth.
        bool ObjectOrdered = false;
        float ObjectOrder = 0.0f;
        bool Is2d = false;
        bool OpaqueAlpha = false;
        SurfaceStyle Style{};
        float Pos[3][3]{};
        float Normal[3][3]{};
        SDL_FColor Color[3]{};
        SDL_FPoint Uv[3]{};
        std::array<SDL_GPUTexture*, 7> AuxiliaryGpuTextures{};
        std::array<std::array<SDL_FPoint, 3>, 7> AuxiliaryUvs{};
        float CubeDirection[3][3]{};
        SDL_GPUTexture* CubeGpuTexture = nullptr;
    };

    struct GpuVertex
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
        float Nx = 0.0f;
        float Ny = 0.0f;
        float Nz = 1.0f;
        float R = 1.0f;
        float G = 1.0f;
        float B = 1.0f;
        float A = 1.0f;
        float U = 0.0f;
        float V = 0.0f;
        float BoxTrR = 0.0f;
        float BoxTrG = 0.0f;
        float BoxTrB = 0.0f;
        float BoxTrA = 0.0f;
        float BoxBrR = 0.0f;
        float BoxBrG = 0.0f;
        float BoxBrB = 0.0f;
        float BoxBrA = 0.0f;
        float BoxBlR = 0.0f;
        float BoxBlG = 0.0f;
        float BoxBlB = 0.0f;
        float BoxBlA = 0.0f;
        float AuxiliaryUvs[7][2]{};
        float CubeDirection[3]{};
    };

    // A vertex of a GPU-resident mesh, in object space; the shader's other inputs come once per instance.
    struct GpuMeshVertex
    {
        float Position[3]{};
        float Normal[3]{};
        float Uv[2]{};
        float Color[4]{};
    };

    struct GpuMeshDraw;

    struct GpuBatch
    {
        SDL_GPUTexture* Texture = nullptr;
        Uint32 FirstVertex = 0;
        Uint32 VertexCount = 0;
        bool Transparent = false;
        bool AlphaDepthWrite = false;
        bool Additive = false;
        bool Is2d = false;
        bool Sprite = false;
        int MatrixGhostMode = -1;
        bool DepthTest = true;
        bool DepthWrite = true;
        bool OpaqueAlpha = false;
        uint32_t StyleHash = 0;
        SurfaceStyle Style{};
        std::array<SDL_GPUTexture*, 7> AuxiliaryTextures{};
        SDL_GPUTexture* CubeTexture = nullptr;
        // Instances of an object mesh drawn from its GPU buffers: the first one's draw, and where their records
        // start among the view's GpuMeshInstance records.
        const GpuMeshDraw* MeshDraw = nullptr;
        Uint32 FirstInstance = 0;
        Uint32 InstanceCount = 0;
        // Static world-space terrain: drawn from its own vertex buffer with the view's terrain indices. A mesh
        // draws IndexCount indices from StaticIndices.
        SDL_GPUBuffer* StaticVertices = nullptr;
        SDL_GPUBuffer* StaticIndices = nullptr;
        Uint32 FirstIndex = 0;
        Uint32 IndexCount = 0;
    };

    struct ViewVertex
    {
        float X = 0.0f;
        float Y = 0.0f;
        float Z = 0.0f;
        float Nx = 0.0f;
        float Ny = 0.0f;
        float Nz = 0.0f;
        SDL_FPoint Uv{};
        SDL_FColor Color{1.0f, 1.0f, 1.0f, 1.0f};
        std::array<SDL_FPoint, 7> AuxiliaryUvs{};
        float CubeX = 0.0f;
        float CubeY = 0.0f;
        float CubeZ = 0.0f;
    };

    struct GpuVertexUniforms
    {
        float ViewProj[16]{};
    };

    // One instance of a GPU-resident mesh, as the engine's VSMesh reads it: the object-to-world and normal
    // matrices by rows, the normal rows' w holding the fade, 1 when lit and 1 to normalise; the colour scale, the
    // texture scale (xy) and scroll (zw), and the material that CPU vertices carry in their box colours.
    struct GpuMeshInstance
    {
        float World[3][4]{};
        float Normal[3][4]{};
        float ColorScale[4]{};
        float UvTransform[4]{};
        float BoxTr[4]{};
        float BoxBr[4]{};
        float BoxBl[4]{};
    };

    static_assert(sizeof(GpuMeshInstance) == 11 * 4 * sizeof(float), "VSMesh reads eleven float4 per instance");

    struct GpuFragmentUniforms
    {
        float DirLightDirection[4]{};
        float DirLightColor[4]{};
        float AmbientColor[4]{};
        float FogColorDist[4]{};
        float Flags[4]{};
        int32_t LightCounts[4]{};
        float PointLights[24][4]{};
        float SpotLights[18][4]{};
    };

    static_assert(sizeof(GpuFragmentUniforms) == 768, "UBO size mismatch");

    struct GpuTextureStageUniforms
    {
        int32_t Stages[8][4]{};
    };

    static_assert(sizeof(GpuTextureStageUniforms) == 128, "texture-stage UBO size mismatch");

    // Read by the Blinn-Phong path and by terrain layers; MaterialUniforms in the shader.
    struct GpuMaterialUniforms
    {
        // The view-to-world rotation; with terrain layers, row 1 also holds the world height's offset in w.
        float ViewToWorld[3][4]{};
        // Whether stage 1 holds a normal map, cube mip levels (0: no reflection), then stage 1's UV scale.
        float Params[4]{};
        // SurfaceStyle's LayerHeights and LayerSlope.
        float LayerHeights[4]{};
        float LayerSlope[4]{};
    };

    static_assert(sizeof(GpuMaterialUniforms) == 96, "material UBO size mismatch");

} // namespace dbc
