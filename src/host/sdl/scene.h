#pragma once
#include "light_catalog.h"
#include "stage_camera.h"

namespace host {
struct Scene {
    lighting::Rig rig;
    lighting::Grid grid;
};
struct View {
    const Scene *scene{};
    stage_camera::Snapshot camera{};
};
View capture_view();
}
