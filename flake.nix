{
  description = "openmetrics-ui — Prometheus + Grafana for Logos modules, as a Basecamp UI module";

  nixConfig = {
    extra-substituters = [ "https://cache.nix.logos.co/public" ];
    extra-trusted-public-keys = [ "public:zaDAOkd+E3cQyFm9J7qejQYd9HoLJc1SJvnk68hNWeI=" ];
  };

  inputs = {
    # 0.4.0 builds the backend as a core module ("backend": "module").
    logos-module-builder.url = "github:logos-co/logos-module-builder/0.4.0";
    openmetrics = {
      url = "github:logos-co/openmetrics-module/v0.1.2";
      inputs.logos-module-builder.follows = "logos-module-builder";
    };
  };

  outputs = inputs@{ logos-module-builder, ... }:
    logos-module-builder.lib.mkLogosQmlModule {
      src = ./.;
      configFile = ./metadata.json;
      flakeInputs = inputs;
    };
}
