/* Retry only SQLite BUSY on the same operation; never replay transactions. */
#ifndef APP_RUNTIME_DB_RETRY_H
#define APP_RUNTIME_DB_RETRY_H
#include "../positron_db/positron_db.h"
static int (*app_db_native_step)(PDbStmtHandle);
static int (*app_db_native_prepare)(PDbHandle,const char *,PDbStmtHandle *);
static int (*app_db_native_begin)(PDbHandle);
static int (*app_db_native_commit)(PDbHandle);
static int app_db_retry_step(PDbStmtHandle statement)
{
    int rc, attempt;
    for(attempt=0;;++attempt) {
        rc=app_db_native_step(statement);
        if(rc!=PDB_BUSY || attempt==12) return rc;
        Sleep(25);
    }
}
static int app_db_retry_prepare(PDbHandle db,const char *sql,PDbStmtHandle *statement)
{
    int rc, attempt;
    for(attempt=0;;++attempt) {
        rc=app_db_native_prepare(db,sql,statement);
        if(rc!=PDB_BUSY || attempt==12) return rc;
        Sleep(25);
    }
}
static int app_db_retry_begin(PDbHandle db)
{
    int rc, attempt;
    for(attempt=0;;++attempt) {
        rc=app_db_native_begin(db);
        if(rc!=PDB_BUSY || attempt==12) return rc;
        Sleep(25);
    }
}
static int app_db_retry_commit(PDbHandle db)
{
    int rc, attempt;
    for(attempt=0;;++attempt) {
        rc=app_db_native_commit(db);
        if(rc!=PDB_BUSY || attempt==12) return rc;
        Sleep(25);
    }
}
#endif
