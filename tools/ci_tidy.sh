#!/usr/bin/env bash
# Use each lane's real compile database. Keep the asset diagnostics filter separate.
set -euo pipefail
suite=$1 preset=$2
build="build/$suite-$preset"

tidy() {
  local -a options=(-p "$build")
  if [[ $1 == --header-filter=* ]]; then
    options+=("$1")
    shift
  fi
  # xargs propagates failures from either worker; no generated shell commands.
  printf '%s\0' "$@" | xargs -0 -n1 -P2 clang-tidy-18 "${options[@]}"
}

case "$suite" in
  core)
    build="build/$preset"
    tidy engine/core/{values,entities}.cpp engine/jobs/jobs.cpp engine/simulation/simulation.cpp \
      engine/world/coordinates/position.cpp engine/effects/particles.cpp game/economy/local_market.cpp \
      game/mining/site.cpp game/combat/arena.cpp game/lifecycle/session.cpp game/docking/berth.cpp \
      tests/{core,jobs,simulation,coordinates,particles,economy,mining,combat,lifecycle,docking}.cpp \
      apps/sim_harness/main.cpp
    tidy '--header-filter=.*/engine/simulation/.*' engine/simulation/region_clock.cpp tests/region_clock.cpp
    if [[ $preset == release ]]; then
      build=build/quest-release
      tidy '--header-filter=.*/(engine/script|game/quests)/.*' engine/script/lua_rule.cpp \
        game/quests/{survey,save}.cpp apps/quest_survey/{main,console}.cpp \
        tests/{quest_script,survey_quest,survey_save}.cpp
      tidy '--header-filter=.*/game/factions/.*' game/factions/outpost.cpp tests/faction_rule_probe.cpp
    fi
    ;;
  flight)
    tidy '--header-filter=.*/sdk/navigation/.*' sdk/navigation/session.cpp
    tidy engine/physics/world.cpp game/flight/{flight,camera,input}.cpp game/travel/{trajectory,journey}.cpp \
      tests/{physics,flight,flight_camera,flight_input,travel}.cpp
    tidy '--header-filter=.*/game/world/.*' game/world/factory_activation.cpp \
      tests/{factory_activation,factory_activation_probe}.cpp
    tidy '--header-filter=.*/game/security/.*' game/security/encounter.cpp tests/{encounter,police_probe}.cpp
    if [[ $preset != debug ]]; then
      tidy '--header-filter=.*/(game/quests|apps/quest_survey)/.*' game/quests/voyage.cpp \
        tests/survey_voyage.cpp apps/quest_survey/console.cpp apps/server/main.cpp
    fi
    ;;
  transport)
    tidy '--header-filter=.*/(engine/net|apps/server|game/client|sdk/net)/.*' \
      engine/net/transport/session.cpp engine/net/dev/issuer.cpp engine/net/protocol/pilot.cpp \
      engine/net/replication/{interest,channel}.cpp apps/server/{pilot_authority,pilot_server,fighter_authority,encounter_authority}.cpp \
      game/client/prediction/{pilot,fighter}.cpp sdk/net/pilot_session.cpp \
      tests/{net_sessions,encounter_loopback,encounter_restart,dev_issuer,flight_protocol,pilot_authority,pilot_prediction,fighter,replication}.cpp
    tidy '--header-filter=.*/benchmarks/fleet/.*' benchmarks/fleet/{scenario,soak}.cpp tests/{fleet,region_fleet}.cpp
    ;;
  persistence)
    tidy '--header-filter=.*/server/persistence/.*' server/persistence/{ledger,economy_worker}.cpp \
      tests/{durable_transfer,economy_worker,economy_latency}.cpp
    ;;
  renderer)
    tidy engine/render/{context,surface,presentation,resources,post,mesh,overlay,environment,vma,scene,scene_draw}.cpp \
      engine/tools/{inspector,reload,gui,ui}.cpp apps/probe/{presentation,capture}.cpp \
      apps/{render_probe,resource_probe,asset_probe,inspector_probe}/main.cpp apps/scene_probe/{main,draw}.cpp \
      apps/scene_workload/{fixture,main,allocations}.cpp tests/{render_environment,render_startup,render_surface}.cpp \
      tests/{wayland_tablets,shader_layout,shader_gpu,assets,inspector,reload,workload}.cpp
    tidy '--header-filter=.*/(engine|game|apps|tests)/.*' apps/flight_demo/{preset,view,main,app,hud_layout}.cpp \
      tests/{flight_hud,flight_scene,audio_mixer,audio_output}.cpp engine/audio/{mixer,output}.cpp
    if [[ $preset == asan ]]; then
      tidy '--header-filter=.*/(engine|game|apps)/.*' apps/flight_demo/survey.cpp
    fi
    tidy '--header-filter=.*/(tools/gpu_memory|tests)/.*' tools/gpu_memory/counters.cpp tests/gpu_memory.cpp
    ;;
  asset)
    python3 tests/asset_tidy.py
    python3 tools/assetc/check_tidy.py --build "$build" --tidy clang-tidy-18
    tidy apps/creator_player/main.cpp
    ;;
  *) exit 2 ;;
esac
