#!/bin/bash

# 1. Compile
echo "--- Compiling ---"
make

# 2. Cleanup old queues to be safe
rm /dev/mqueue/osdoc_* 2>/dev/null
rm /dev/mqueue/client_* 2>/dev/null

# 3. Create an input file for the FIRST run (Write Data)
echo "C0 WRITE 0 0 SavedData 100" > input.txt
echo "C0 SLEEP 500" >> input.txt

# 4. Start Server in background
./build/server &
SERVER_PID=$!
sleep 1

# 5. Run Client to write data
./build/client 0
sleep 1

# 6. Kill Server (This triggers save_matrix_state)
echo "--- Killing Server (Simulating Crash/Stop) ---"
kill -SIGINT $SERVER_PID
wait $SERVER_PID 2>/dev/null

# 7. Check if output.txt exists
if [ -f "output.txt" ]; then
    echo "--- output.txt found. Content: ---"
    cat output.txt
else
    echo "ERROR: output.txt was not created!"
    exit 1
fi

echo ""
echo "--- Restarting Server (Should Load Data) ---"

# 8. Create input file for SECOND run (Read Data)
# We read (0,0). If persistence works, it should be 'SavedData'.
echo "C0 READ 0 0" > input.txt
echo "C0 SLEEP 100" >> input.txt

# 9. Start Server again (It should read output.txt now)
./build/server &
SERVER_PID=$!
sleep 1

# 10. Run Client to read
echo "--- Client Reading Data ---"
./build/client 0 > client_output.log

# 11. Kill Server
kill -SIGINT $SERVER_PID
wait $SERVER_PID 2>/dev/null

# 12. Verify
if grep -q "Value: 'SavedData'" client_output.log; then
    echo "✅ PASS: Persistence working! Data was reloaded."
else
    echo "❌ FAIL: Could not find 'SavedData' in client output."
    cat client_output.log
fi

# Cleanup
rm client_output.log input.txt