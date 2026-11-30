// Exports an overview of SceShell for reading outside Ghidra:
//   <out>/imports.tsv      every imported function (library, name, address)
//   <out>/functions.tsv    every function (address, name, size)
//   <out>/strings/<tag>.c  decompiled functions that reference each string of interest
// usage (headless): -postScript ExportOverview.java <out-dir> <string> [<string>...]
//@category MKD

import ghidra.app.decompiler.*;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;

public class ExportOverview extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        File out = new File(args[0]);
        new File(out, "strings").mkdirs();
        Listing listing = currentProgram.getListing();
        FunctionManager fm = currentProgram.getFunctionManager();

        try (PrintWriter w = new PrintWriter(new File(out, "functions.tsv"))) {
            for (Function f : fm.getFunctions(true))
                w.printf("%s\t%s\t%d%n", f.getEntryPoint(), f.getName(), f.getBody().getNumAddresses());
        }
        try (PrintWriter w = new PrintWriter(new File(out, "imports.tsv"))) {
            for (Function f : fm.getExternalFunctions()) {
                ExternalLocation loc = f.getExternalLocation();
                w.printf("%s\t%s%n", loc.getLibraryName(), f.getName());
            }
            // Vita imports are often thunks/stubs inside the program: list named stubs too.
            for (Function f : fm.getFunctions(true))
                if (f.isThunk() || f.getParentNamespace().getName().startsWith("Sce"))
                    w.printf("%s\t%s\t%s%n", f.getParentNamespace().getName(), f.getName(), f.getEntryPoint());
        }

        DecompInterface dec = new DecompInterface();
        dec.openProgram(currentProgram);
        for (int i = 1; i < args.length; i++) {
            String needle = args[i];
            Set<Function> users = new TreeSet<>((a, b) -> a.getEntryPoint().compareTo(b.getEntryPoint()));
            for (Data d : listing.getDefinedData(true)) {
                if (!d.hasStringValue()) continue;
                Object v = d.getValue();
                if (v == null || !v.toString().equals(needle)) continue;
                for (Reference r : getReferencesTo(d.getAddress())) {
                    Function f = fm.getFunctionContaining(r.getFromAddress());
                    if (f != null) users.add(f);
                }
            }
            String tag = needle.replaceAll("[^A-Za-z0-9_]", "_");
            try (PrintWriter w = new PrintWriter(new File(out, "strings/" + tag + ".c"))) {
                w.printf("// functions referencing \"%s\": %d%n%n", needle, users.size());
                for (Function f : users) {
                    DecompileResults res = dec.decompileFunction(f, 120, monitor);
                    w.printf("// ===== %s @ %s =====%n", f.getName(), f.getEntryPoint());
                    w.println(res.decompileCompleted() ? res.getDecompiledFunction().getC() : "// decompile failed: " + res.getErrorMessage());
                }
            }
            println(needle + ": " + users.size() + " functions");
        }
        dec.dispose();
    }
}
