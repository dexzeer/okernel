// appended to the SERVED resources/testharness.js by the testharness runner's server
// (run_th.py): the callbacks register before any test runs, so nothing depends on
// snippet timing. Prints one "WPT <verdict> | <name> :: <message>" console line per
// test plus a final WPT-DONE — the runner parses those from wbrowse's stdout.
(function () {
    const fmt = function (t) {
        const st = ['PASS', 'FAIL', 'TIMEOUT', 'NOTRUN'][t.status] !== undefined ? ['PASS', 'FAIL', 'TIMEOUT', 'NOTRUN'][t.status] : 'UNKNOWN';
        return 'WPT ' + st + ' | ' + t.name + (t.status === 1 && t.message ? ' :: ' + String(t.message).replace(/\s+/g, ' ').slice(0, 400) : '');
    };
    if (typeof add_result_callback === 'function') add_result_callback(function (t) { console.log(fmt(t)); });
    if (typeof add_completion_callback === 'function') add_completion_callback(function (tests, status) {
        console.log('WPT-DONE ' + (status && status.status));
        // nothing printed by the result callback when the harness ran zero tests: say so
        if (tests && tests.length === 0) console.log('WPT NOTRUN | <no tests in file>');
    });
})();
