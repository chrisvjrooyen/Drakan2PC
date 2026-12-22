#include "model_motion.h"
#include "model_motion_worker.h"
#include <atomic>
#include <cassert>
#include <cstring>
#include <iostream>
#include <limits>
using namespace gsr;
// Motion-only snapshots (SceneModels::motionOnly): an instance that was left out of the previous snapshot while it
// stood still brings its previous transform; the result must be what the full previous snapshot gives.
static void motionOnlyContract() {
    auto mesh = std::make_shared<SceneModelMesh>();
    mesh->identity = 1;
    mesh->topology = 123;
    mesh->nativeId = 2;
    mesh->triangles.resize(1);
    mesh->triangles[0].position[1][0] = 10;
    mesh->triangles[0].position[2][1] = 10;
    SceneModelInstance stood;
    stood.object = 100;
    stood.generation = 1;
    stood.transform[0] = stood.transform[5] = stood.transform[10] = 1;
    SceneModelInstance moved = stood;
    moved.transform[3] = 7;

    auto fullBefore = std::make_shared<SceneModels>();
    fullBefore->level = 1;
    fullBefore->meshes.push_back(mesh);
    fullBefore->instances.push_back(stood);
    auto fullNow = std::make_shared<SceneModels>(*fullBefore);
    fullNow->instances[0] = moved;
    motion::Models full;
    full.commit(fullBefore);
    const auto want = full.prepare(*fullNow, false);
    assert(want.matched == 1 && want.vertices.size() == 3);

    auto leanBefore = std::make_shared<SceneModels>();
    leanBefore->level = 1;
    leanBefore->motionOnly = true; // the object stood still: left out
    auto leanNow = std::make_shared<SceneModels>();
    leanNow->level = 1;
    leanNow->motionOnly = true;
    leanNow->meshes.push_back(mesh);
    SceneModelInstance carried = moved;
    carried.hasPreviousTransform = true;
    std::memcpy(carried.previousTransform, stood.transform, sizeof(stood.transform));
    leanNow->instances.push_back(carried);
    motion::Models lean;
    lean.commit(leanBefore);
    const auto got = lean.prepare(*leanNow, false);
    assert(got.matched == 1 && got.vertices.size() == 3);
    for (size_t v = 0; v < 3; ++v)
        assert(!std::memcmp(got.vertices[v].current, want.vertices[v].current, 12) &&
               !std::memcmp(got.vertices[v].previous, want.vertices[v].previous, 12));
    // no carried transform: rejected, as an object that was not in the previous snapshot always was
    leanNow->instances[0].hasPreviousTransform = false;
    assert(lean.prepare(*leanNow, false).rejected == 1);
    // the carried transform is ignored outside motion-only snapshots and when the previous snapshot has the object
    leanNow->instances[0].hasPreviousTransform = true;
    leanNow->motionOnly = false;
    assert(lean.prepare(*leanNow, false).rejected == 1);
    leanNow->motionOnly = true;
    carried.previousTransform[3] = 99; // would give another previous position
    leanNow->instances[0] = carried;
    motion::Models both;
    both.commit(fullBefore);
    const auto preferred = both.prepare(*leanNow, false);
    assert(preferred.vertices.size() == 3 && preferred.vertices[0].previous[0] == want.vertices[0].previous[0]);
    // a see-through object before the move has no motion, exactly as with a previous entry
    carried.previousTransform[3] = 0;
    carried.previousOpacity = .5f;
    leanNow->instances[0] = carried;
    assert(lean.prepare(*leanNow, false).rejected == 1);
    static_assert(sceneModelsMotionOnly(false, true) && !sceneModelsMotionOnly(true, true) &&
                  !sceneModelsMotionOnly(false, false) && !sceneModelsMotionOnly(true, false));
}

// The worker runs one preparation at a time, in order, and finish() returns only after it: what it wrote is then the
// caller's to read. Its destructor runs a task that is still waiting.
static void workerContract() {
    int runs = 0; // no atomic: finish() must order the accesses
    std::atomic<bool> release{false}, begun{false};
    std::thread::id worker;
    {
        motion::ModelWorker w;
        assert(!w.finish()); // nothing submitted
        w.submit([&] {
            begun = true;
            while (!release)
                std::this_thread::yield();
            worker = std::this_thread::get_id();
            ++runs;
        });
        while (!begun) // a task the thread has begun is waited for
            std::this_thread::yield();
        std::thread later([&] { release = true; });
        w.finish();
        assert(runs == 1 && worker != std::this_thread::get_id());
        later.join();
        for (int n = 0; n < 2000; ++n)
            w.submit([&runs, n] {
                assert(runs == n + 1);
                ++runs;
            });
        w.finish();
        assert(runs == 2001 && !w.finish());
        // One the thread has not begun runs in finish(), on this thread.
        unsigned here = 0;
        for (int n = 0; n < 200; ++n) {
            w.submit([&here, self = std::this_thread::get_id()] { here += std::this_thread::get_id() == self; });
            w.finish();
        }
        std::cout << "tasks taken over by finish(): " << here << " of 200\n";
        w.submit([&runs] { ++runs; });
    }
    assert(runs == 2002);
    std::cout << "PASS model worker: one task at a time, results visible after finish()\n";
}

int main() {
    motionOnlyContract();
    workerContract();
    motion::Models history;
    auto scene = std::make_shared<SceneModels>();
    scene->level = 1;
    auto mesh = std::make_shared<SceneModelMesh>();
    mesh->identity = 1;
    mesh->topology = 123;
    mesh->nativeId = 2;
    mesh->triangles.resize(1);
    mesh->triangles[0].position[1][0] = 10;
    mesh->triangles[0].position[2][1] = 10;
    scene->meshes.push_back(mesh);
    SceneModelInstance i;
    i.object = 100;
    i.generation = 1;
    i.transform[0] = i.transform[5] = i.transform[10] = 1;
    scene->instances.push_back(i);
    assert(history.prepare(*scene, false).vertices.empty());
    history.commit(scene);
    assert(history.prepare(*scene, false).vertices.empty());
    auto moved = std::make_shared<SceneModels>(*scene);
    moved->instances[0].transform[3] = 7;
    auto f = history.prepare(*moved, false);
    assert(f.matched == 1 && f.vertices.size() == 3);
    assert(f.vertices[0].current[0] == 7 && f.vertices[0].previous[0] == 0);
    assert(history.prepare(*moved, true).vertices.empty());
    auto pose = std::make_shared<SceneModelMesh>(*mesh);
    pose->identity = 2;
    pose->triangles[0].position[0][1] = 3;
    moved->meshes[0] = pose;
    f = history.prepare(*moved, false);
    assert(f.vertices[0].current[1] == 3 && f.vertices[0].previous[1] == 0);
    pose->topology = 124;
    assert(history.prepare(*moved, false).vertices.empty());
    pose->topology = 123;
    moved->instances[0].generation = 2;
    assert(history.prepare(*moved, false).vertices.empty());
    moved->instances[0].generation = 1;
    moved->level = 2;
    assert(history.prepare(*moved, false).vertices.empty());
    moved->level = 1;
    moved->instances.push_back(moved->instances[0]);
    assert(history.prepare(*moved, false).vertices.empty());
    moved->instances.pop_back();
    moved->instances[0].opacity = .5f;
    assert(history.prepare(*moved, false).vertices.empty());
    moved->instances[0].opacity = 1;
    moved->instances[0].opacity = std::numeric_limits<float>::quiet_NaN();
    assert(history.prepare(*moved, false).vertices.empty());
    moved->instances[0].opacity = std::numeric_limits<float>::infinity();
    assert(history.prepare(*moved, false).vertices.empty());
    moved->instances[0].opacity = 1;
    scene->instances[0].opacity = std::numeric_limits<float>::quiet_NaN();
    assert(history.prepare(*moved, false).vertices.empty());
    scene->instances[0].opacity = 1;
    auto texture = std::make_shared<SceneModelTexture>();
    texture->flags = 8;
    texture->pixels.resize(128 * 128, 0x80ffffff);
    moved->textures.push_back(texture);
    pose->triangles[0].material = 0;
    f = history.prepare(*moved, false);
    assert(f.vertices.size() == 3 && f.vertices[0].alphaTexture == 0);
    // Hundreds of unused resident materials must not be copied into moving
    // actor guides; source indices are remapped only after valid poses survive.
    moved->textures.resize(200, texture);
    pose->triangles[0].material = 199;
    f = history.prepare(*moved, false);
    assert(f.textures.size() == 1 && f.vertices[0].alphaTexture == 0);
    assert(f.textures[0].pixels.size() == texture->pixels.size() &&
           f.textures[0].pixels.data() == texture->pixels.data());
    // The explicit-previous form (used on the builder thread) and a reused frame give the same result.
    {
        motion::Models::Frame reused;
        motion::Models::Scratch scratch;
        reused.vertices.resize(50); // stale content must not survive
        motion::Models::prepareFrom(history.previous().get(), *moved, false, reused, scratch);
        assert(reused.matched == f.matched && reused.rejected == f.rejected &&
               reused.vertices.size() == f.vertices.size() && reused.textures.size() == f.textures.size());
        for (size_t n = 0; n < f.vertices.size(); ++n)
            assert(std::memcmp(&reused.vertices[n], &f.vertices[n], sizeof(f.vertices[n])) == 0);
        motion::Models::prepareFrom(nullptr, *moved, false, reused, scratch);
        assert(reused.vertices.empty() && reused.textures.empty() && reused.matched == 0);
    }
    texture->flags = 0;
    f = history.prepare(*moved, false);
    assert(f.vertices.size() == 3 && f.textures.empty());
    texture->flags = 0x80000;
    assert(history.prepare(*moved, false).vertices.empty());
    history.reset();
    assert(history.prepare(*moved, false).vertices.empty());
    std::cout << "PASS native model translation/deformation correspondence, lifetime, level, topology, ambiguity, "
                 "alpha and reset\n";
}
