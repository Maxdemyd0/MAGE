// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#pragma once
#include "core/Export.h"
// MAGE - Project Metropolis in the engine: the renderer-independent city (src/city) hooked into the
// ECS, renderer (through MeshLibrary / MeshComponent), physics and environment systems.
//
// Modes: main menu, Explore (third person on foot, enter/drive the car with F), Cinematic Showcase
// (camera paths + time-of-day / weather shots), Benchmark (repeatable fly-through), plus an in-engine
// City Editor window (F6) built on the validated CityEditor model.

#include "city/CameraPath.h"
#include "city/CityEditor.h"
#include "city/CityGeometry.h"
#include "city/CitySim.h"
#include "city/CityWorld.h"
#include "core/ECS.h"
#include "core/Camera.h"
#include "gameplay/GameplayDriver.h"
#include "scene/CityAudio.h"

#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace mage {

class Engine;
class Testbed;

class MAGE_API CityDemo {
public:
    enum class Mode { Menu, Explore, Showcase, Benchmark };

    struct Options {
        std::string cityFile = "city/metropolis.json";  // relative to the asset directory (or absolute)
        std::string showcaseFile = "city/showcase.json";
        Mode mode = Mode::Menu;
        int vehicles = 90;
        int pedestrians = 160;
        uint64_t seed = 2026;
        double startHour = 15.0;
        float clockScale = 0.0f;       // sim seconds of clock per real second (0 = frozen clock)
        float rain = 0.0f;
        float showcaseStart = 0.0f;    // seconds into the showcase / benchmark route (screenshots of a given shot)
        bool hasPlayerStart = false;   // --city-player x z: start the on-foot player there (car stays on Main Street)
        float playerStartX = 0.0f, playerStartZ = 0.0f;
        bool soak = false;             // --city-soak: endless mode / weather / clock / renderer / rebuild cycling with memory logging
        std::string soakCsv;
    bool detailLod = true;         // hide small static detail far from the camera (--city-no-lod)
    bool postEffects = true;       // bloom + ambient occlusion on the Vulkan display path (--city-no-post)
    bool hideStats = false;        // --city-clean: no statistics overlay (recordings)
    double soakRebuildSeconds = 600.0;   // --city-soak-rebuild <s>
        bool vehicleLineup = false;    // --city-lineup: parks one of every vehicle model (and pedestrians) in a row on Main Street (visual checks)
        bool startInCar = false;       // Explore starts inside the car (driving captures)
        bool openEditor = false;       // start with the editor window and top-down editor camera
        bool gameplayCheck = false;
        std::string gameplayCapture;
        bool editSelfTest = false;     // --city-edit-test: edit the city through CityEditor, rebuild it live and log the outcome
    };

    CityDemo();
    ~CityDemo();

    // Call after Engine::Init and before Testbed::Build (it fills the testbed's spawn).
    bool Prepare(Engine& engine, Testbed& testbed, const Options& options);
    // Call after Testbed::Build: creates geometry, colliders and the living city.
    bool Start(Engine& engine, Testbed& testbed);
    // Per frame, after Testbed::Update (this may override the camera).
    void Update(Engine& engine, Testbed& testbed, float dt);
    void DrawUI(Engine& engine, Testbed& testbed);
    void FixedGameplay(Engine& engine, float dt);
    bool GameplayCheckPassed() const { return m_gameplayCheckStage == 10; }
    // Streetlights, headlights, brake lights, signals and lit windows as real local lights (Vulkan display only; the GL path ignores them).
    void SubmitLights(Engine& engine, Testbed& testbed);
    uint32_t LightsSubmitted() const { return m_lightsSubmitted; }
    const CityAudioStats& AudioStatsCity() const { return m_cityAudio.Stats(); }

    bool OwnsCamera() const { return m_mode != Mode::Explore || m_editorCamera; }
    Mode GetMode() const { return m_mode; }
    void SetMode(Engine& engine, Testbed& testbed, Mode mode);
    bool WantsQuit() const { return m_quit; }
    bool BenchmarkMode() const { return m_mode == Mode::Benchmark; }
    bool EditorCheckPassed() const { return m_editorCheckPassed; }
    std::string SummaryLine() const;

    // Environment (time / weather) for scripted screenshots.
    void SetHour(double hour);
    void SetRain(float rain);

    const city::CityGeometry& Geometry() const { return m_geometry; }
    size_t StaticEntityCount() const { return m_static.size(); }

private:
    struct Piece { uint32_t mesh = 0; glm::vec3 albedo{0.8f}; glm::vec3 emissive{0.0f}; city::MaterialClass material = city::MaterialClass::Paint; int texture = -1; };
    struct PartAsset { std::string name; glm::vec3 pivot{0.0f}; std::vector<Piece> pieces; };
    struct ModelAsset { std::vector<PartAsset> parts; float height = 1.5f, length = 4.5f; };

    bool BuildCity(Engine& engine, const city::CityDesc& desc, const city::DistrictDesc& district, bool keepCamera);
    void DestroyStatic(Engine& engine);
    void SpawnStatic(Engine& engine);
    void UpdateDetailLod(Engine& engine);
    // Static detail that can be hidden with distance. Meshes stay resident: this is visibility LOD, not asset streaming.
    struct DetailItem { Entity entity = NullEntity; glm::vec3 min{0.0f}, max{0.0f}; float range = 0.0f; };
    std::vector<DetailItem> m_detail;
    size_t m_detailCursor = 0, m_detailHidden = 0;
    void CreateTextures(Engine& engine);
    void SpawnSignals(Engine& engine);
    void SpawnLineup(Engine& engine);
    void SoakTick(Engine& engine, Testbed& testbed, float dt);
    std::vector<Piece> Upload(Engine& engine, const city::CityMeshData& mesh, const std::string& name);
    const ModelAsset& Model(Engine& engine, bool vehicle, uint32_t variant);
    void AttachAgent(Engine& engine, Entity e, const city::CityAgentComponent& agent);
    void DetachAgent(Engine& engine, Entity e);
    void SyncAgents(Engine& engine);
    void SyncSignals(Engine& engine);
    void SyncAudio(Engine& engine, float dt);
    CitySurface SurfaceAt(const glm::vec3& p) const;
    void SyncEnvironment(Engine& engine);
    bool AcquireTraffic(Engine& engine, size_t seat);
    bool PromoteVehicle(Engine& engine, Entity entity, size_t seat);
    void SyncTrafficOwnership(Engine& engine);
    void UpdateExploreCamera(Engine& engine, float dt);
    void CheckGameplay(Engine& engine, float dt);
    bool CheckOnFoot(Engine& engine, float dt);            // movement, crouch, jump, cameras, carry, managed script
    void SyncVehicleDamage(Engine& engine, float dt);      // darker bodywork, smoke and a HUD line for damaged cars
    int m_footStage = 0;
    float m_footTime = 0.0f, m_footPeak = 0.0f, m_damageSmoke = 0.0f, m_playerDamage = 0.0f;
    glm::vec3 m_footStart{0.0f};
    Entity m_footCrate = NullEntity, m_footProbe = NullEntity;
    std::unordered_map<uint32_t, glm::vec3> m_undamagedAlbedo;
    void FeedPlayer(Engine& engine, Testbed& testbed, float dt);
    void UpdateCameraModes(Engine& engine, Testbed& testbed, float dt);
    void DrawMenu(Engine& engine, Testbed& testbed);
    void DrawStats(Engine& engine);
    void DrawEditor(Engine& engine, Testbed& testbed);
    void ApplyEditedCity(Engine& engine, Testbed& testbed);
    bool GroundRay(Engine& engine, glm::vec2 mouse, glm::vec2& out) const;
    // Viewport mouse editing, separated from Input so that the self-test can drive it with a synthetic pointer.
    struct EditorPointer { glm::vec2 position{0.0f}; bool leftDown = false, leftPressed = false, rightPressed = false; };
    void HandleEditorPointer(Engine& engine, const EditorPointer& pointer);
    bool CheckEditorMouse(Engine& engine);

    Options m_options;
    Mode m_mode = Mode::Menu;
    bool m_quit = false, m_started = false;
    bool m_showStats = false, m_showEditor = false, m_showSettings = false;
    city::CityDesc m_desc;
    city::DistrictDesc m_district;
    city::CityGeometry m_geometry;
    std::unique_ptr<city::CitySim> m_sim;
    std::unique_ptr<city::CityWorld> m_world;
    std::vector<Entity> m_static;                         // geometry + colliders (rebuilt with the city)
    struct SignalLens { Entity entity = NullEntity; city::NodeId node = 0; int phase = 0; };
    std::vector<SignalLens> m_lenses;
    std::vector<std::pair<Entity, glm::vec3>> m_emissiveStatic;   // lit windows / lamps / signs: scaled by the night factor
    struct WetSurface { Entity entity = NullEntity; float roughness = 0.9f; glm::vec3 albedo{0.5f}; };
    std::vector<WetSurface> m_wetStatic;                          // roads / ground: glossier and darker while it rains
    float m_wet = 0.0f;
    float m_night = 0.0f;
    uint32_t m_lightsSubmitted = 0;
    double m_soakTime = 0.0, m_soakNextLog = 10.0, m_soakNextMode = 60.0, m_soakNextPt = 60.0, m_soakNextRebuild = 600.0, m_soakNextWeather = 20.0;
    int m_soakModeIndex = 0, m_soakRebuilds = 0, m_soakPtToggles = 0;
    float m_soakRain = 0.0f;
    // stall attribution (soak only): frames over 50 ms are logged with what had just happened
    double m_soakModeAt = 0.0, m_soakRebuildAt = -100.0, m_soakPtAt = -100.0, m_soakWorstMs = 0.0;
    int m_soakSlowFrames = 0, m_soakStalls = 0;
    uint64_t m_soakSpawned = 0;
    void SoakGameplay(Engine& engine);      // enter / drive / exit a traffic car, knock-downs and crouching during the soak
    double m_soakNextAction = 5.0;
    int m_soakEntries = 0, m_soakExits = 0, m_soakKnockdowns = 0, m_soakRefused = 0;
    Entity m_soakCar = NullEntity;
    bool m_soakDrove = false;
    int m_soakDrives = 0;
    std::FILE* m_soakCsv = nullptr;
    std::vector<ModelAsset> m_vehicleModels, m_pedModels;
    std::vector<bool> m_vehicleModelBuilt, m_pedModelBuilt;
    uint32_t m_uploadCounter = 0;
    std::unordered_map<uint64_t, std::vector<Piece>> m_uploadCache;
    uint32_t m_uploadReuse = 0;
    size_t m_vehicleParts = 0;

    CityAudio m_cityAudio;
    uint32_t m_textures[6][2] = {};     // city PBR textures: base colour, normal

    // Camera modes.
    GameplayDriver m_driver;
    ThirdPersonCameraController m_follow;
    bool m_firstPerson = false;
    float m_walkZoom = 4.2f, m_carZoom = 7.2f;
    Entity m_gameplayCheckCar = NullEntity, m_gameplaySecondOccupant = NullEntity;
    uint32_t m_gameplayCheckAi = city::kNone;
    uint32_t m_pedRig = 0xFFFFFFFFu;
    int m_gameplayCheckStage = 0;
    float m_gameplayCheckTime = 0.0f;
    bool m_ragdollCaptured = false;
    glm::vec2 m_passengerStart{0.0f};
    city::ShowcaseSequence m_showcase;
    double m_modeTime = 0.0;
    float m_fade = 0.0f;
    bool m_showTimeline = false, m_timelinePaused = false;
    bool m_lensOwned = false, m_savedDof = false;
    float m_savedFocus = 0.0f, m_savedFStop = 5.6f;
    int m_timelineShot = 0, m_timelineKey = 0;
    std::string m_shotName;
    float m_menuAngle = 0.0f;
    int m_lastWeatherClass = -1;
    glm::vec2 m_prevPlayer{0.0f};
    bool m_havePrevPlayer = false;
    float m_hourSlider = 15.0f, m_rainSlider = 0.0f, m_clockScale = 0.0f;
    int m_settingsVehicles = 90, m_settingsPeds = 160;
    float m_frameMsAvg = 0.0f;
    double m_hourOverride = -1.0;

    // Editor.
    std::unique_ptr<city::CityEditor> m_editor;
    int m_tool = 0;
    glm::vec2 m_roadStart{0.0f};
    bool m_haveRoadStart = false;
    city::EditorHit m_selected;
    bool m_editorNeedsApply = false;
    std::string m_editorMessage;
    int m_editorLanes = 1;
    float m_editorSpeed = 11.1f;
    bool m_dragging = false;
    int m_selfTestStage = 0;
    bool m_editorCheckPassed = false;
    double m_selfTestTime = 0.0;
    bool m_editorCamera = false;
    glm::vec2 m_editorCamXZ{210.0f, 200.0f};
    float m_editorCamHeight = 220.0f;
    char m_filePath[260] = "assets/city/metropolis_edited.json";
    bool WorldToScreen(Engine& engine, const glm::vec3& p, glm::vec2& out) const;
};

} // namespace mage
