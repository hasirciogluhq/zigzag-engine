# Security

Please do not open a public issue for a security problem.

Report it privately through the repository's **Security → Report a vulnerability** page on GitHub. Include what is affected (for example `network.dll` packet handling or asset loading), how to reproduce it, and what an attacker could do.

You will get an answer as soon as the report has been read. A fix is published together with a note describing the problem once it is ready.

The parts most exposed to untrusted input are `network.dll` (bytes from the network) and `assets.dll` (model files). The engine is in development and has no supported release yet: fixes land on the main branch.
