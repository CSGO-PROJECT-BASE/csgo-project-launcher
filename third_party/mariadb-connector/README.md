# MariaDB Connector/C

The host needs this to talk to its database. The headers are here. The built library is not.

1. Get MariaDB Connector/C 3.x for Windows, 64-bit, from mariadb.com, or build it from its source with Visual Studio 2022.
2. Put `mariadbclient.lib` in the `lib` folder next to this file.

Without it the player launcher still builds, but a host built that way cannot reach a database.

MariaDB Connector/C has the GNU Lesser General Public License, version 2.1.
