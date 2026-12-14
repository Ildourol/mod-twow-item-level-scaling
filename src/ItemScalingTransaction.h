/*
 * Copyright (C) 2026+ Turtle WoW Module Contributors
 * mod-twow-item-level-scaling
 */

#pragma once

#include "Database/SqlOperations.h"
#include <functional>
#include <string>
#include <utility>

// Use the normal VMaNGOS DB worker and transaction implementation while
// reporting the actual commit result to the module's persistence state.
class ItemScalingTransaction final : public SqlTransaction
{
public:
    ItemScalingTransaction(uint32 serialId, std::function<void(bool)> completion)
        : SqlTransaction(serialId), _completion(std::move(completion)) {}

    void AddStatement(std::string const& sql)
    {
        DelayExecute(new SqlPlainRequest(sql.c_str()));
    }

    bool Execute(SqlConnection* connection) override
    {
        bool const committed = SqlTransaction::Execute(connection);
        _completion(committed);
        return committed;
    }

private:
    std::function<void(bool)> _completion;
};
