# Security

Report a security problem [privately](https://github.com/remcom/esphome-component/security/advisories/new),
not in a public issue. Fixes are made in the latest release only.

The Modbus TCP servers of `grid_meter` and `sunspec` have no authentication, because the protocol has none.
Keep them on a trusted network and limit who can connect with `allowed_ips`.
