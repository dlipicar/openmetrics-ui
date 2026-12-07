{
  description = "openmetrics-ui v2 — Sandboxed Qt-free C++20 openmetrics_ui_backend + QML UI (.lgx v1) for Logos Basecamp";

  inputs = {
    logos-sdk-common.url = "github:logos-co/logos-sdk-common/e701e580de3b497ed4d1d22a11bc7292c000124c";
    logos-sdk-cpp = {
      url = "github:logos-co/logos-sdk-cpp/25e33c3eb0cb4cb97b3d798373dee7a791fa68ff";
      inputs.logos-sdk-common.follows = "logos-sdk-common";
    };
    logos-core-nim = {
      url = "github:logos-co/logos-core-nim/d8f754ccd553f42e6cd0d87668da932daf3e7cbb";
      inputs.logos-sdk-common.follows = "logos-sdk-common";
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
      url = "github:logos-co/logos-module-builder/logos-core-nim";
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

          metricsSourceCddl = "${logos-sdk-common}/logos_sdk_common/contracts/lcn_metrics_source.cddl";
          lcnUiModelCddl = "${logos-view-module}/contracts/lcn_ui_model.cddl";

          # Generated client headers + embedded CBOR schemas for `openmetrics_module` v1
          # and `lcn.metrics_source`.
          clientHeaders = pkgs.runCommand "openmetrics-ui-client-headers"
            {
              nativeBuildInputs = [
                lcnCommon
                logosSdkCpp
                pkgs.python3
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

              python3 - "$out/openmetrics_module_types.h" "LOGOS_DOCUMENT_openmetrics_ROOT" "$out/openmetrics_module.root" <<'PY'
              import re, sys
              text = open(sys.argv[1]).read()
              prefix = sys.argv[2]
              words = [re.search(rf"#define {prefix}_{i} 0x([0-9a-fA-F]+)ULL", text).group(1).zfill(16) for i in range(4)]
              open(sys.argv[3], "w").write("".join(words).lower())
              PY

              python3 - "$out/lcn_NS_metrics_source_types.h" "LOGOS_DOCUMENT_lcn_NS_metrics_source_ROOT" "$out/lcn_metrics_source.root" <<'PY'
              import re, sys
              text = open(sys.argv[1]).read()
              prefix = sys.argv[2]
              words = [re.search(rf"#define {prefix}_{i} 0x([0-9a-fA-F]+)ULL", text).group(1).zfill(16) for i in range(4)]
              open(sys.argv[3], "w").write("".join(words).lower())
              PY

              python3 ${./tools/embed_schema_cbor.py} \
                ${./contracts/external/openmetrics_module.cddl} \
                $out/openmetrics_module_schema.hpp \
                --namespace openmetrics_ui_schemas \
                --symbol kOpenmetricsModuleSchemaCbor \
                --guard LOGOS_OPENMETRICS_UI_OPENMETRICS_MODULE_SCHEMA_HPP

              python3 ${./tools/embed_schema_cbor.py} \
                ${metricsSourceCddl} \
                $out/lcn_metrics_source_schema.hpp \
                --namespace openmetrics_ui_schemas \
                --symbol kLcnMetricsSourceSchemaCbor \
                --guard LOGOS_OPENMETRICS_UI_LCN_METRICS_SOURCE_SCHEMA_HPP

              test -s $out/openmetrics_module_client.hpp
              test -s $out/lcn_NS_metrics_source_client.hpp
              test -s $out/openmetrics_module_schema.hpp
              test -s $out/lcn_metrics_source_schema.hpp
            '';

          # Canonical signed `.lgx` v1 package built via `mkLogosUiLgxPackage`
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
              echo "openmetrics_module.root: $(cat ${clientHeaders}/openmetrics_module.root)"
              echo "lcn_metrics_source.root: $(cat ${clientHeaders}/lcn_metrics_source.root)"
              cat "${openmetricsUiLgx}/verify-report.txt"
              echo "---"
              cat "${openmetricsUiLgx}/conform-report.txt"
              echo "PASSED openmetrics-ui-lgx-verify-check"
            } | tee "$out/report.txt"
          '';
        in
        {
          packages = {
            openmetrics-ui = openmetricsUiLgx;
            default = openmetricsUiLgx;
            inherit clientHeaders contractRoot;
          };
          checks = {
            lgx-verify = lgxVerifyCheck;
            lcn-conform = openmetricsUiLgx.backendModule.conformCheck;
            unit-and-contract-tests = unitAndContractTests;
            default = pkgs.runCommand "openmetrics-ui-all-checks" { } ''
              mkdir -p $out
              cat "${lgxVerifyCheck}/report.txt" > "$out/report.txt"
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
