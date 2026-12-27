# Contributing

Reports from real devices are as useful as code: several protocols here are reverse-engineered. Use the
[issue forms](https://github.com/remcom/esphome-component/issues/new/choose), and open an issue before you
start on a large change.

## Pull requests

1. Install the tools: `pip install -r requirements.txt && pre-commit install`.
2. Make the change. The code follows
   [ESPHome's own standards](https://github.com/esphome/esphome/blob/dev/AGENTS.md); components do not depend
   on each other. [CLAUDE.md](CLAUDE.md) describes how each component works and how to add a new one.
3. Update `docs/<component>.md`, and add a line to the next release in `CHANGELOG.md` when users notice the
   change.
4. Run the tests: see [Running tests](README.md#running-tests). Hardware is not needed; say in the pull
   request if you did test on a device.

CI has to pass. Pull requests that only change documentation skip the compile jobs. A pull request is merged
as one commit, with its title as the commit message.

## License

Contributions are published under the license of this repository: GPLv3 for C++ and MIT for everything else,
see [LICENSE](LICENSE). Keep the notice of code you port from another project.
