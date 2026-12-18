{
  description = "openmetrics-ui v2 — Sandboxed Qt-free C++20 openmetrics_ui_backend + QML UI (.lgx v1) for Logos Basecamp";

  inputs = {
    # logos-sdk-cpp master 7b55e84: generated clients carry their contract root and schema response
    # (`route_request()`, since 30b904e), request keys are 128 random bits (G339), and the route lease
    # (`RouteLease`, on logos-sdk-common 3686c61: docs/ROUTE-LEASE.md) keeps the route. logos-sdk-common
    # is the one it pins.
    logos-sdk-cpp.url = "github:logos-co/logos-sdk-cpp/7b55e8460867f928dcba8763bdfc63502c25f1cc";
    logos-sdk-common.follows = "logos-sdk-cpp/logos-sdk-common";
    # No `inputs.logos-sdk-common.follows` on core: core's nimble-deps guard holds logos-sdk-common at its
    # nimble.lock (v0.1.11, e701e580), so core keeps the one its own flake.lock holds (e701e580) while the
    # SDK and the clients take 3686c61 through logos-sdk-cpp (e701e580..3686c61: README,
    # docs/ROUTE-LEASE.md, lcn_conform.nim and testing/* only). The follow comes back once core's lock
    # moves to a common at or after 3686c61 (after the core hold lifts).
    logos-core-nim = {
      url = "github:logos-co/logos-core-nim/d8f754ccd553f42e6cd0d87668da932daf3e7cbb";
    };
    logos-view-module = {
      url = "github:logos-co/logos-view-module/logos-core-nim";
      flake = false;
    };
    logos-view-module-runtime = {
      url = "github:logos-co/logos-view-module-runtime/logos-core-nim";
      flake = false;
    };
    logos-module-builder = {
      url = "github:logos-co/logos-module-builder/3675b41531c641433eb9d1bb4b40f22e900faccb";
      inputs.logos-sdk-cpp.follows = "logos-sdk-cpp";
      inputs.logos-sdk-common.follows = "logos-sdk-common";
      inputs.logos-core-nim.follows = "logos-core-nim";
      inputs.logos-view-module-v2.follows = "logos-view-module";
      inputs.logos-view-module-runtime-v2.follows = "logos-view-module-runtime";
    };
    nixpkgs.follows = "logos-sdk-cpp/nixpkgs";
  };

  outputs =
    {
      self,
      nixpkgs,
      logos-sdk-common,
      logos-sdk-cpp,
      logos-core-nim,
      logos-view-module,
      logos-view-module-runtime,
      logos-module-builder,
    }:
    let
      inherit (nixpkgs) lib;
      systems = [
        "aarch64-darwin"
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems = f: lib.genAttrs systems f;

      perSystem =
        system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
          isDarwin = pkgs.stdenv.hostPlatform.isDarwin;
          ext = if isDarwin then "dylib" else "so";
          stdenv = if isDarwin then pkgs.llvmPackages_21.stdenv else pkgs.gcc15Stdenv;

          lcnCommon = logos-sdk-common.packages.${system}.lcn-common;
          logosSdkCpp = logos-sdk-cpp.packages.${system}.logos-sdk-cpp;
          mkLogosUiLgxPackage = logos-module-builder.lib.mkLogosUiLgxPackageFor system;
          mkLogosAppLgxPackage = logos-module-builder.lib.mkLogosAppLgxPackageFor system;

          metricsSourceCddl = "${logos-sdk-common}/logos_sdk_common/contracts/lcn_metrics_source.cddl";
          lcnUiModelCddl = "${logos-view-module}/contracts/lcn_ui_model.cddl";

          # Generated client headers for `openmetrics_module` v1 and `lcn.metrics_source`. Each client
          # carries its contract's root and the `logos.schema_response` its routes need
          # (`route_request()`).
          clientHeaders = pkgs.runCommand "openmetrics-ui-client-headers"
            {
              nativeBuildInputs = [
                lcnCommon
                logosSdkCpp
              ];
            }
            ''
              set -euo pipefail
              mkdir -p $out

              lcn-common describe --out:$out ${./contracts/external/openmetrics_module.cddl}
              logos-cpp-gen render $out/openmetrics_module.lcnbd --out:$out
              logos-cpp-gen client $out/openmetrics_module.lcnbd --out:$out

              lcn-common describe --out:$out ${metricsSourceCddl}
              logos-cpp-gen render $out/lcn_NS_metrics_source.lcnbd --out:$out
              logos-cpp-gen client $out/lcn_NS_metrics_source.lcnbd --out:$out

              test -s $out/openmetrics_module_client.hpp
              test -s $out/lcn_NS_metrics_source_client.hpp
            '';

          # Canonical signed `.lgx` v1 package built via legacy `mkLogosUiLgxPackage` (kept until Phase 6 [D32])
          openmetricsUiLgx = mkLogosUiLgxPackage {
            packageName = "openmetrics-ui";
            version = "1.0.0";
            src = ./.;
            moduleName = "openmetrics_ui_backend";
            libName = "openmetrics_ui_backend";
            contractFile = ./contracts/openmetrics_ui_backend.cddl;
            supportFiles = [ lcnUiModelCddl ];
            qmlDir = ./src/qml;
            iconsDir = ./src/icons;
            appMeta = {
              display_name = "Metrics";
              description = "Live OpenMetrics telemetry and charts for Logos Basecamp";
              category = "monitoring";
              main_qml = "Main.qml";
              icon = "icon.png";
              backend_module = "openmetrics_ui_backend";
              intent_actions = [ ];
              min_basecamp_version = "2.0.0";
            };
            cmakeFlags = [
              "-DLOGOS_CLIENTS_DIR=${clientHeaders}"
            ];
            devSign = true;
            runConform = true;
          };

          # [G1280, G1281, G1285, B2-C1, B2-C5] Qt6-free multi-module `qt-host.presentation.1` `.lgx` package
          # (`openmetrics_ui_backend` + `openmetrics_ui_view`), built via `mkLogosAppLgxPackage`.
          openmetricsAppLgx = mkLogosAppLgxPackage {
            packageName = "openmetrics-ui";
            version = "1.0.0";
            src = ./.;
            moduleName = "openmetrics_ui_backend";
            libName = "openmetrics_ui_backend";
            contractFile = ./contracts/openmetrics_ui_backend.cddl;
            supportFiles = [ lcnUiModelCddl ];
            viewModuleName = "openmetrics_ui_view";
            qmlDir = ./src/qml;
            iconsDir = ./src/icons;
            entry = "Main.qml";
            title = "Metrics";
            icon = "icon.png";
            cmakeFlags = [
              "-DLOGOS_CLIENTS_DIR=${clientHeaders}"
            ];
            devSign = true;
            runConform = true;
          };

          contractRoot = pkgs.runCommand "openmetrics-ui-backend-root" { nativeBuildInputs = [ pkgs.python3 ]; } ''
            mkdir -p $out
            python3 - "${openmetricsUiLgx.generated}/openmetrics_ui_backend_types.h" "LOGOS_DOCUMENT_openmetrics_ui_ROOT" "$out/openmetrics_ui_backend.root" <<'PY'
            import re, sys
            text = open(sys.argv[1]).read()
            prefix = sys.argv[2]
            words = [re.search(rf"#define {prefix}_{i} 0x([0-9a-fA-F]+)ULL", text).group(1).zfill(16) for i in range(4)]
            open(sys.argv[3], "w").write("".join(words).lower())
            PY
          '';

          # C++20 unit + C ABI contract test suite
          unitAndContractTests = stdenv.mkDerivation {
            name = "openmetrics-ui-backend-tests";
            dontUnpack = true;
            buildPhase = ''
              set -eo pipefail
              c++ -std=c++20 -O2 -fvisibility=hidden -Wall -Wextra -Wpedantic -Werror -pthread \
                -I${./src} \
                -I${logosSdkCpp}/include \
                -I${logos-view-module}/include \
                -I${openmetricsUiLgx.generated} \
                -I${clientHeaders} \
                -o test_openmetrics_ui_backend \
                ${./tests/test_openmetrics_ui_backend.cpp} \
                ${./src/openmetrics_parser.cpp} \
                ${./src/openmetrics_ui_engine.cpp} \
                ${lib.optionalString (!isDarwin) "-ldl"}
              ./test_openmetrics_ui_backend "${openmetricsUiLgx}/lib/libopenmetrics_ui_backend.${ext}" | tee report.txt
              grep -q 'OPENMETRICS_UI_BACKEND_TESTS_OK' report.txt
              # openmetrics_module's route on the SDK's lease, against a Runtime Control whose routes end.
              c++ -std=c++20 -O2 -fvisibility=hidden -Wall -Wextra -Wpedantic -Werror -Wno-missing-field-initializers \
                -pthread \
                -I${./src} \
                -I${./tests} \
                -I${logosSdkCpp}/include \
                -I${logos-view-module}/include \
                -I${clientHeaders} \
                -o test_route_lease \
                ${./tests/test_route_lease.cpp} \
                ${./src/logos_openmetrics_client.cpp}
              ./test_route_lease | tee -a report.txt
              grep -q 'OPENMETRICS_ROUTE_LEASE_TESTS_OK' report.txt
            '';
            installPhase = ''
              mkdir -p $out
              cp report.txt $out/
            '';
          };

          lgxVerifyCheck = pkgs.runCommand "openmetrics-ui-lgx-verify-check" { } ''
            set -euo pipefail
            mkdir -p $out
            test -s "${openmetricsUiLgx}/openmetrics-ui-1.0.0.lgx"
            test -s "${openmetricsUiLgx}/verify-report.txt"
            test -s "${openmetricsUiLgx}/conform-report.txt"
            test -s "${openmetricsUiLgx}/qmltypes/openmetrics_ui_backend.qmltypes"
            test -s "${openmetricsUiLgx}/qmltypes/qmldir"
            grep -q 'package: openmetrics-ui 1.0.0' "${openmetricsUiLgx}/verify-report.txt"
            grep -q 'module: openmetrics_ui_backend' "${openmetricsUiLgx}/verify-report.txt"
            grep -q 'name: "OpenmetricsUiBackendReplica"' "${openmetricsUiLgx}/qmltypes/openmetrics_ui_backend.qmltypes"
            grep -q 'name: "OpenmetricsUiBackendTargetsListModel"' "${openmetricsUiLgx}/qmltypes/openmetrics_ui_backend.qmltypes"
            grep -q 'name: "OpenmetricsUiBackendMetricsListModel"' "${openmetricsUiLgx}/qmltypes/openmetrics_ui_backend.qmltypes"
            {
              echo "openmetrics_ui_backend.root: $(cat ${contractRoot}/openmetrics_ui_backend.root)"
              cat "${openmetricsUiLgx}/verify-report.txt"
              echo "---"
              cat "${openmetricsUiLgx}/conform-report.txt"
              echo "PASSED openmetrics-ui-lgx-verify-check"
            } | tee "$out/report.txt"
          '';

          # [G1280, B2-C1, B2-C5] Verify multi-module `qt-host.presentation.1` `.lgx` package
          # (`openmetrics_ui_backend` + `openmetrics_ui_view`).
          appLgxVerifyCheck = pkgs.runCommand "openmetrics-ui-app-lgx-verify-check"
            {
              nativeBuildInputs = [
                openmetricsAppLgx.lcnViewKit
                openmetricsAppLgx.lcnViewStub
                pkgs.b3sum
              ];
            }
            ''
              set -euo pipefail
              mkdir -p $out
              test -s "${openmetricsAppLgx}/openmetrics-ui-1.0.0.lgx"
              test -s "${openmetricsAppLgx}/verify-report.txt"
              test -s "${openmetricsAppLgx}/conform-report.txt"
              grep -q 'package: openmetrics-ui 1.0.0' "${openmetricsAppLgx}/verify-report.txt"
              grep -q 'module: openmetrics_ui_backend' "${openmetricsAppLgx}/verify-report.txt"
              grep -q 'module: openmetrics_ui_view' "${openmetricsAppLgx}/verify-report.txt"
              ! grep -q '^\[FAIL\]' "${openmetricsAppLgx}/conform-report.txt"

              vdir="$(find "${openmetricsAppLgx}/staged/variants" -mindepth 1 -maxdepth 1 -type d | head -n 1)"
              vid="$(basename "$vdir")"
              case "$vid" in
                linux-x86_64) stubPlat="linux-x86_64"; stubExt="so" ;;
                linux-aarch64) stubPlat="linux-aarch64"; stubExt="so" ;;
                darwin-aarch64) stubPlat="darwin-arm64"; stubExt="dylib" ;;
                *) echo "unexpected variant id: $vid" >&2; exit 1 ;;
              esac

              # Verify untouched format-1 stub digest [STUB-FORMAT.md §6.1].
              want="$(lcn-viewstub digest --format 1 --platform "$stubPlat" openmetrics_ui_view)"
              got="$(b3sum --no-names "$vdir/lib/libopenmetrics_ui_view.view.$stubExt")"
              [ "$want" = "$got" ] || { echo "stub digest mismatch: $got != $want" >&2; exit 1; }

              # Verify mandatory B2-C1 backend descriptor + schema response inside `openmetrics_ui_view/`.
              cmp "$vdir/openmetrics_ui_view/backend.lcnbd" "${openmetricsAppLgx.generated}/openmetrics_ui_backend.lcnbd"
              cmp "$vdir/openmetrics_ui_view/backend.schema.cbor" "${openmetricsAppLgx.generated}/openmetrics_ui_backend.schema.cbor"
              test -f "$vdir/openmetrics_ui_view/Main.qml"
              test -f "$vdir/openmetrics_ui_view/SparklineCanvas.qml"
              test -f "$vdir/openmetrics_ui_view/ClipboardProxy.qml"
              test -f "$vdir/openmetrics_ui_view/SelectableText.qml"
              test -f "$vdir/openmetrics_ui_view/icon.png"
              test -f "$vdir/openmetrics_ui_view/view.cbor"

              # Re-verify staged view directory via `lcn-view-kit`'s `logos-qml-check --view-dir`.
              logos-qml-check --view-dir "$vdir/openmetrics_ui_view"

              {
                echo "variant: $vid"
                echo "stub_digest: $got"
                cat "${openmetricsAppLgx}/verify-report.txt"
                echo "---"
                cat "${openmetricsAppLgx}/conform-report.txt"
                echo "PASSED openmetrics-ui-app-lgx-verify-check"
              } | tee "$out/report.txt"
            '';
        in
        {
          packages = {
            openmetrics-ui = openmetricsUiLgx;
            ui-lgx = openmetricsUiLgx;
            app-lgx = openmetricsAppLgx;
            default = openmetricsUiLgx;
            inherit clientHeaders contractRoot;
          };
          checks = {
            lgx-verify = lgxVerifyCheck;
            app-lgx-verify = appLgxVerifyCheck;
            lcn-conform = openmetricsUiLgx.backendModule.conformCheck;
            unit-and-contract-tests = unitAndContractTests;
            default = pkgs.runCommand "openmetrics-ui-all-checks" { } ''
              mkdir -p $out
              cat "${lgxVerifyCheck}/report.txt" > "$out/report.txt"
              cat "${appLgxVerifyCheck}/report.txt" >> "$out/report.txt"
              cat "${unitAndContractTests}/report.txt" >> "$out/report.txt"
            '';
          };
        };

      bySystem = forAllSystems perSystem;
    in
    {
      packages = forAllSystems (s: bySystem.${s}.packages);
      checks = forAllSystems (s: bySystem.${s}.checks);
    };
}
