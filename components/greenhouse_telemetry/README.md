# Greenhouse telemetry component

This component submits the three fixed integration-test measurements to
`POST /api/v1/measurements`, one request at a time. It validates each metric
against the supplied registry range, builds the single-measurement JSON body,
and reports each HTTP result. HTTP 202 means accepted for processing; it does
not establish database persistence.

## Local API key configuration

Run `idf.py menuconfig`, open **Greenhouse Telemetry Configuration**, and set
**Device API key** to the device's API key. The value is stored in the local,
Git-ignored `sdkconfig` file and is passed only in the `X-API-Key` request
header. Do not commit `sdkconfig`, paste the key into source files, or share
configuration dumps or logs containing it. The firmware never logs the key.

The SNTP server and synchronization timeout are configurable under
**Greenhouse Time Configuration**. The default server is `pool.ntp.org`.
