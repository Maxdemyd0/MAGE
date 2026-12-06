// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Maxdemyd0 and MAGE contributors
#include "animation/AnimationSystem.h"
#include "core/Camera.h"
#include "core/Input.h"
#include "physics/PhysicsWorld.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace mage;
namespace {

constexpr float dt = 1.0f / 60.0f;
int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

BodyHandle Box(PhysicsWorld& world, glm::vec3 p, glm::vec3 he, MotionType motion = MotionType::Static, uint64_t user = 0) {
    BodyDesc box;
    box.position = p;
    box.halfExtents = he;
    box.motion = motion;
    box.layer = motion == MotionType::Static ? ObjectLayer::StaticWorld : ObjectLayer::DynamicProp;
    box.userData = user;
    box.mass = 12.0f;
    box.continuousCollision = true;
    return world.CreateBody(box);
}

Rig MakeRig() {
    Rig rig;
    rig.nodes.resize(3);
    rig.nodes[1].parent = 0;
    rig.nodes[1].rest.translation = {0.1f,-1,0};
    rig.nodes[2].parent = 1;
    rig.nodes[2].rest.translation = {-0.1f,-1,0};
    AnimationClip clip;
    clip.name = "Travel";
    AnimationTrack track;
    track.node = 0;
    track.translation.times = {0,1};
    track.translation.values = {{0,0,0},{0,0,2}};
    clip.tracks.push_back(track);
    FinalizeClip(clip);
    rig.clips.push_back(clip);
    return rig;
}

void Animation() {
    const Rig rig = MakeRig();
    const auto& clip = rig.clips[0];
    CHECK(glm::distance(RootMotionDelta(rig,clip,0.75f,1.25f,true), {0,0,1}) < 0.001f);
    CHECK(glm::distance(RootMotionDelta(rig,clip,0.2f,-0.2f,true), {0,0,-0.8f}) < 0.001f);
    CHECK(CrossedAnimationMarker(0.1f,0.8f,1.2f,1.0f,true));
    CHECK(CrossedAnimationMarker(0.9f,0.1f,-0.2f,1.0f,true));
    CHECK(!CrossedAnimationMarker(0.1f,0.1f,0.25f,1.0f,true));
    Pose base = rig.RestPose(), overlay = base;
    overlay[0].translation.x += 10;
    overlay[1].translation.x += 2;
    ApplyPoseLayer(rig, base, overlay, 0.5f, 1, true);
    CHECK(base[0].translation.x == 0 && std::abs(base[1].translation.x - 1.1f) < 0.001f);
    AnimatorComponent animator;
    CHECK(PlayClip(animator, rig, 0, 0.2f, true, 1.0f));
    animator.time = 0.25f;
    CHECK(PlayClip(animator, rig, 0, 0.2f, true, 1.3f));
    CHECK(animator.time == 0.25f && animator.speed == 1.3f);
    base = rig.RestPose();
    const glm::vec3 target(0.25f,-1.65f,0.15f);
    CHECK(SolveFootIK(rig,base,0,1,2,target,{0,1,0},1.0f));
    std::vector<glm::mat4> globals;
    ComputeGlobals(rig,base,globals);
    CHECK(glm::distance(glm::vec3(globals[2][3]), target) < 0.01f);
}

void PhysicsAndCamera() {
    PhysicsWorld world;
    CHECK(world.Init(1024,0));
    Box(world, {0,-0.5f,0}, {40,0.5f,40});
    Box(world, {0,1.55f,2.5f}, {1,0.20f,0.9f});
    const BodyHandle wall = Box(world,{0,1.5f,-2.5f},{2,1.5f,0.15f},MotionType::Static,77);
    CHECK(std::abs(world.SphereClearance({0,1.5f,0},{0,0,-1},5,0.2f) - 2.15f) < 0.02f);
    CHECK(world.SphereClearance({0,1.5f,0},{0,0,-1},5,0.2f,wall) == 5.0f);
    Camera camera;
    Input input;
    ThirdPersonCameraController controller;
    controller.shoulder = 0;
    controller.Update(camera,input,{0,0,0},{0,0,0},0,dt,false,false,[&](const auto& origin,const auto& dir,float d) {
        return world.SphereClearance(origin,dir,d,0.2f);
    });
    CHECK(camera.position.z > -2.18f && camera.position.z < -2.0f);
    world.DestroyBody(wall);
    const float contracted = camera.position.z;
    controller.Update(camera,input,{0,0,0},{0,0,0},0,dt,false,false,{});
    CHECK(camera.position.z < contracted && camera.position.z > contracted - 0.4f);

    const auto character = world.CreateCharacter({},120);
    CHECK(world.SetCharacterHeight(character, 1.12f));
    CharacterMove move;
    move.velocity = {0,0,2.0f};
    CharacterState state;
    for (int i=0;i<80;++i) state = world.UpdateCharacter(character,move,dt);
    CHECK(state.grounded && state.position.z > 2.1f);
    CHECK(!world.SetCharacterHeight(character,1.8f));
    for (int i=0;i<75;++i) state = world.UpdateCharacter(character,move,dt);
    CHECK(world.SetCharacterHeight(character,1.8f));

    const auto prop = Box(world,{5,4,0},{0.3f,0.3f,0.3f},MotionType::Dynamic,99);
    bool contact = false;
    for (int i=0;i<300;++i) {
        world.Step(dt);
        for (const auto& event : world.Contacts())
            if ((event.ownerA == 99 || event.ownerB == 99) && event.approachSpeed > 1.0f) contact = true;
    }
    CHECK(contact && !world.IsActive(prop));
    world.AddImpulse(prop,{0,25,0});
    CHECK(world.IsActive(prop));
    Box(world,{5,2,3},{1,2,0.04f});
    const auto ccd = Box(world,{5,2,0},{0.1f,0.1f,0.1f},MotionType::Dynamic,100);
    world.SetLinearVelocity(ccd,{0,0,350.0f});
    world.Step(dt);
    glm::vec3 position;
    glm::quat rotation;
    world.GetBodyTransform(ccd,position,rotation);
    CHECK(position.z < 3.0f && position.z > 2.0f);
}

void Ragdolls() {
    PhysicsWorld world;
    CHECK(world.Init(128,0));
    Box(world, {0,-0.5f,0}, {20,0.5f,20});
    std::vector<RagdollPart> parts(2);
    parts[0].position = {0,2.1f,0};
    parts[0].halfExtents = {0.2f,0.20f,0.16f};
    parts[1].position = {0,1.62f,0};
    parts[1].joint = {0,1.86f,0};
    parts[1].parent = 0;
    const auto ragdoll = world.CreateRagdoll(parts, {2,1,0});
    CHECK(ragdoll != InvalidRagdoll);
    const auto a = world.RagdollBody(ragdoll, 0), b = world.RagdollBody(ragdoll, 1);
    glm::vec3 pa, pb;
    glm::quat ra, rb;
    for (int i=0;i<12;++i) world.Step(dt);
    world.GetBodyTransform(a, pa, ra);
    CHECK((ra * glm::vec3(0,1,0)).y < 0.98f);
    for (int i=0;i<238;++i) world.Step(dt);
    world.GetBodyTransform(a, pa, ra);
    world.GetBodyTransform(b, pb, rb);
    CHECK(std::isfinite(glm::length(pa)) && pa.y > 0.10f && pa.y < 0.85f);
    CHECK(glm::distance(pa,pb) < 0.58f && glm::distance(pa,pb) > 0.16f);
    world.DestroyRagdoll(ragdoll);
    CHECK(!world.IsValid(a) && !world.IsValid(b));
    parts[1].parent = 1;
    CHECK(world.CreateRagdoll(parts, {0,0,0}) == InvalidRagdoll);
}

void Vehicles() {
    for (const auto profile : {VehicleProfile::Sedan,VehicleProfile::Sport,VehicleProfile::Heavy}) {
        PhysicsWorld world;
        world.Init(1024,0);
        Box(world,{0,-0.5f,0},{180,0.5f,180});
        auto desc = MakeVehicleProfile(profile);
        BodyHandle body;
        const auto vehicle = world.CreateRaycastVehicle(desc,123,body);
        CHECK(vehicle != InvalidVehicle && world.GetWheelCount(vehicle) == 4);
        world.SetSurfaceFriction([](uint64_t, const glm::vec3&) { return 0.55f; });
        for (int i=0;i<100;++i) world.Step(dt);
        CHECK(world.GetVehicleTelemetry(vehicle).wheelsInContact == 4);
        float load = 0.0f;
        for (int i=0;i<4;++i) {
            const auto wheel = world.GetWheelState(vehicle,i);
            load += wheel.suspensionImpulse;
            CHECK(wheel.contact && std::abs(wheel.frictionScale - 0.55f) < 0.01f);
        }
        CHECK(std::abs(load - desc.tuning.mass * 9.81f * dt) < desc.tuning.mass * 9.81f * dt * 0.20f);
        for (int i=0;i<210;++i) {
            world.SetVehicleInput(vehicle,0.75f,i<120 ? 0.0f : 0.22f,0,0);
            world.Step(dt);
        }
        const auto moving = world.GetVehicleTelemetry(vehicle);
        CHECK(moving.speedKmh > 12 && moving.gear > 0);
        for (int i=0;i<160;++i) {
            world.SetVehicleInput(vehicle,0,0,1,0);
            world.Step(dt);
        }
        CHECK(world.GetVehicleTelemetry(vehicle).speedKmh < 1.5f);
    }
}

template<class Work>
void Benchmark(const char* name, int frames, Work work) {
    const auto start = std::chrono::steady_clock::now();
    for (int i=0;i<frames;++i) work(i);
    const double ms = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    std::printf("%s: %.4f ms/tick, %d ticks\n", name, ms / frames, frames);
}

void Benchmarks() {
    constexpr int count=48, ticks=1800;
    PhysicsWorld world;
    world.Init(4096,0);
    Box(world,{0,-0.5f,0},{400,0.5f,400});
    CharacterHandle characters[count];
    for (int i=0;i<count;++i) characters[i]=world.CreateCharacter(CharacterDesc{{float(i*3),0,0}},0);
    Benchmark("character / 48 capsules",ticks,[&](int i) {
        CharacterMove move;
        move.velocity.z = i % 120 < 60 ? 3.0f : -3.0f;
        for (auto c : characters) world.UpdateCharacter(c,move,dt);
    });
    for (auto c : characters) world.DestroyCharacter(c);
    for (int i=0;i<count;++i) Box(world,{i*2.0f,3,0},{0.4f,0.4f,0.4f},MotionType::Dynamic);
    Benchmark("physics / 48 dynamic boxes",ticks,[&](int i) {
        if (i % 60 == 0) {
            std::vector<BodyHandle> bodies;
            world.QueryBodiesInBox({-1,0,-1},{150,5,1},bodies,true);
            for (auto body : bodies) if (world.GetMass(body) > 0.0f) world.AddImpulse(body,{0,30,0});
        }
        world.Step(dt);
    });
    PhysicsWorld vehicles;
    vehicles.Init(4096,0);
    Box(vehicles,{0,-0.5f,0},{400,0.5f,400});
    VehicleHandle cars[12];
    for (int i=0;i<12;++i) {
        auto desc=MakeVehicleProfile(VehicleProfile::Sedan);
        desc.position={i*4.0f,1,0};
        BodyHandle body;
        cars[i]=vehicles.CreateRaycastVehicle(desc,i+1,body);
    }
    Benchmark("vehicle / 12 sedans incl. physics",ticks,[&](int i) {
        for (auto car : cars) vehicles.SetVehicleInput(car,i % 180 < 75 ? 0.65f : 0.0f,0,i % 180 >= 75 ? 1.0f : 0.0f,0);
        vehicles.Step(dt);
    });
    Rig rig=MakeRig();
    rig.nodes.resize(64);
    for (int i=3;i<64;++i) rig.nodes[i].parent=i-1;
    Pose a,b;
    std::vector<glm::mat4> globals;
    Benchmark("animation / 48 64-node poses, sample-blend-globals",ticks,[&](int i) {
        for (int n=0;n<count;++n) {
            SamplePose(rig,rig.clips[0],float((i+n)%60)*dt,true,a);
            SamplePose(rig,rig.clips[0],float((i+n+30)%60)*dt,true,b);
            BlendPoses(a,b,0.5f,a);
            ComputeGlobals(rig,a,globals);
        }
    });
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1],"--benchmark") == 0) Benchmarks();
    else { Animation(); PhysicsAndCamera(); Ragdolls(); Vehicles(); }
    return failures == 0 ? 0 : 1;
}
