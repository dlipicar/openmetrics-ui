{
  description = "openmetrics-ui — Prometheus + Grafana for Logos modules, as a Basecamp UI module";

  nixConfig = {
    extra-substituters = [ "https://cache.nix.logos.co/public" ];
    extra-trusted-public-keys = [ "public:zaDAOkd+E3cQyFm9J7qejQYd9HoLJc1SJvnk68hNWeI=" ];
  };

  inputs = {
    logos-design-system.url = "github:logos-co/logos-design-system";
    logos-module-builder = {
      url = "github:logos-co/logos-module-builder/0.3.3";
      inputs.logos-design-system.follows = "logos-design-system";
    };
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
