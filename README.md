# moon-factory

Banc de rétro-compilation statique pour **Rune Factory 3** (Nintendo DS, USA, code `BRFE`).

Le projet transforme les modules ARM9/ARM7 et les overlays de la ROM en banques C
recompilées, avec `external/ndsrecomp`. Un hôte SDL3 (le « host ») suit les
premiers sauts de code non couverts (hits Tier-3) et les manques de dispatch,
les enregistre, puis les « soigne » (heal) en ajoutant des points d'entrée et en
régénérant les banques.

> Ce dépôt ne contient aucune donnée de la ROM : ni ROM, ni BIOS, ni firmware,
> ni banques générées. Fournissez votre propre dump de ROM.

## Prérequis

- Linux (testé), `cmake` ≥ 3.24, `ninja`, `g++` (C++20, C11), `python3` (stdlib)
- SDL3 (configuration CMake `SDL3`)
- Les sous-modules : `external/ndsrecomp` et `external/recomp-ui`
  (`git submodule update --init --recursive`)
- Votre ROM : `rom/rf3-usa.nds` (SHA-1 attendu :
  `121b5dfdde869e828f9dfbb2f139e970bf25a8b8`)

## Arborescence

| Chemin | Rôle |
| --- | --- |
| `src/` | Hôte `moon-factory` : fenêtre SDL3/OpenGL, tableau de bord ImGui, client TCP du serveur de debug ndsrecomp, enregistreur de heal. |
| `include/moon/` | En-têtes publics de l'hôte. |
| `tools/rf3_extract.py` | Extrait les modules de la ROM et génère `config/rf3/*`. Seule étape qui lit la ROM. |
| `tools/build_banks.py` | Compile toutes les banques configurées avec `nds_recompile`. |
| `tools/heal.py` | Transforme les hits enregistrés en points d'entrée et reconstruit la banque concernée. |
| `tools/hooks.py` | Génère le catalogue de hooks compilés depuis `records/hooks/catalog.jsonl`. |
| `config/rf3/` | `manifest.json`, `game.toml`, `arm9.toml`, `arm7.toml`, `overlays/*.toml`. |
| `records/heal/` | Journal append-only `functions.jsonl` (statuts `recorded`, `healed`, `failed`, `needs_review`, `excluded`). |
| `records/hooks/` | Catalogue des hooks (`catalog.jsonl`). |
| `generated/` | Banques C générées et modules extraits (ignorés par git). |
| `scripts/` | Scripts d'enveloppe pour les étapes ci-dessus. |
| `tests/` | Tests C++ (`ctest`) et Python (`unittest`). |

## Démarrage rapide

```bash
# 1. Sous-modules
git submodule update --init --recursive

# 2. Extraire les modules de la ROM et générer les configs
scripts/extract.sh

# 3. Compiler le rétro-compilateur ndsrecomp
scripts/build-recompiler.sh

# 4. Générer les banques recompilées
scripts/build-banks.sh

# 5. Construire et tester l'hôte desktop
scripts/build.sh

# 6. Lancer l'hôte
scripts/run.sh
```

Les banques recompilées et l'hôte compilé ne suffisent pas : il faut aussi
construire le runner `nds_runner` de `external/ndsrecomp`, qui exécute la ROM
recompilée.

```bash
scripts/build-runner.sh
```

Le runner n'a pas besoin des dumps BIOS/firmware : il est configuré pour
FreeBIOS et le firmware généré. Exemple de lancement avec le serveur de debug :

```bash
./build/runner/nds_runner external/ndsrecomp/bios \
    --rom rom/rf3-usa.nds --serve --port 19842 \
    --freebios --generated-firmware --boot direct \
    --diagnostics on
```

Puis attacher l'hôte en mode TCP :

```bash
./build/moon-factory --repo . --tcp --port 19842 --drive
```

Options utiles de l'hôte : `--auto-heal`, `--heal-threshold N`, `--auto-hook`,
`--dispatch-log FILE`, `--viewport original|landscape|portrait`, `--no-ui`,
`--skip-launcher`, `--mock`, `--help`.

## Scripts

| Script | Effet |
| --- | --- |
| `scripts/extract.sh` | Extrait ARM9, ARM7 et overlays ; écrit `config/rf3/manifest.json`, `game.toml`, `arm9.toml`, `arm7.toml`, `overlays/ovNN.toml` et `generated/rf3/modules/*.bin`. Les configs existantes sont conservées sans `--force-configs`. |
| `scripts/build-recompiler.sh` | Construit `external/ndsrecomp/recompiler/build/nds_recompile`. |
| `scripts/build-banks.sh` | Compile les banques de chaque module configuré (`tools/build_banks.py`). |
| `scripts/build-runner.sh` | Construit `build/runner/nds_runner` avec les banques de `generated/banks/rf3` et FreeBIOS. |
| `scripts/heal.sh` | Lance `tools/heal.py`. Rapport seul sans `--apply`. |
| `scripts/build.sh` | Configure, compile et teste l'hôte (`ctest`). Options : `--debug`, `--release`, `--no-tests`, `--clean`, `-j N`. |
| `scripts/run.sh` | Lance l'hôte (le compile d'abord si absent). |

Variables utiles : `BUILD_DIR`, `BUILD_TYPE`, `JOBS`, `ROM`, `PYTHON`,
`NDS_RUNNER_BUILD_DIR`, `NDS_GENERATED_DIR`.

## Boucle de heal

1. Le runner pose une question ouverte (hors Tier-3) sur un PC. L'hôte
   enregistre le hit dans `records/heal/functions.jsonl`.
2. `tools/heal.py` relit les enregistrements (la dernière ligne gagne par
   `cpu:pc:mode`), retrouve le module unique dont les octets correspondent à
   ceux exécutés, ajoute un bloc `[[entry_point]]` dans le TOML du module,
   relance `nds_recompile` pour ce module et ajoute une ligne de statut.

```bash
scripts/heal.sh                      # rapport, aucune modification
scripts/heal.sh --apply --recheck    # applique, reconstruit les banques, nettoie les statuts
scripts/heal.sh --apply --json --limit 10
scripts/heal.sh --compact            # réécrit le journal (hors ligne)
```

Statuts :

- `healed` : point d'entrée ajouté et banque reconstruite.
- `config_written` : point d'entrée écrit, banque non reconstruite.
- `needs_review` : cas ambigu (chevauchée de modules, octets non reconnus).
- `excluded` : code qui ne peut pas venir de la ROM, par exemple code ITCM
  écrit au runtime ou zone sécurisée KEY1 chargée par le boot ROM
  (`0x02000000`–`0x020007FF`).
- `failed` : erreur de reconstruction ; réessayer avec `--retry-failed`.

Les statuts s'ajoutent en fin de fichier (`append-only`). Le journal ne doit
pas être modifié à la main en cours de session. `records/heal/needs_review.jsonl`
est un extrait dérivé, élagué automatiquement quand les records correspondants
ne sont plus en `needs_review`.

## Hooks

`records/hooks/catalog.jsonl` est la source de vérité. `tools/hooks.py` le
valide et génère `hook_catalog.generated.{h,cpp}` pendant la compilation CMake.
Chaque ligne donne une adresse, le CPU, le mode (`arm`, `thumb`, `any`), une
catégorie et une note. `--check` vérifie le catalogue sans rien écrire.

## Tests

```bash
python3 -m unittest discover -s tests/python   # tools Python (heal, hooks, extraction)
ctest --test-dir build --output-on-failure      # tests C++ et Python via CMake
```

`scripts/build.sh` lance `ctest` après la compilation. Les tests Python
couvrent la résolution des hits, l'exclusion des zones non recompilables,
l'élagage de `needs_review.jsonl`, la validation des hooks et l'extraction.

## Licence et limites

- Rune Factory 3 et tout contenu associé appartiennent à leurs ayants droit
  (Marvelous / Neverland). Ce dépôt ne distribue aucun contenu du jeu.
- `external/ndsrecomp` et `external/recomp-ui` sont des sous-modules : ne pas
  les modifier ici ; toute correction doit passer par leur propre dépôt.
- Ne jamais commiter `rom/`, `bios/`, `generated/banks/`, `generated/rf3/`,
  les sauvegardes `*.sav`, les journaux ni les dumps BIOS/firmware.
